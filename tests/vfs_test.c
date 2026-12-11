/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE 1
#include "vfs.h"
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <unistd.h>
#include "miniz.h"
extern int __real_open(const char *, int, ...);
extern int __real_close(int);
extern ssize_t __real_write(int, const void *, size_t);
extern ssize_t __real_read(int, void *, size_t);
extern off_t __real_lseek(int, off_t, int);
extern void *__real_malloc(size_t);
extern void *__real_realloc(void *, size_t);
static size_t allocation_limit = SIZE_MAX;
static unsigned checkpoint_allocations,checkpoint_releases;
static int checkpoint_alloc_budget = -1;
static unsigned io_depth, io_calls[4];
static size_t io_bytes[4];
static void *protected_staging;
static size_t protected_staging_size;
static int protect_after_nv_io;
static void observe_io(int begin, int writing, size_t bytes)
{
    assert(writing >= HLP_IO_READ && writing <= HLP_IO_BACKGROUND);
    if (begin) { assert(!io_depth && !bytes); io_depth = 1; }
    else { assert(io_depth == 1); io_depth = 0; ++io_calls[writing]; io_bytes[writing] += bytes; }
    /* Closing the final NV descriptor leaves the whole CRAM0 chip owned by
     * the bridge, even after a failed save or a read-only checkpoint load. */
    if(!begin&&protect_after_nv_io&&writing<=HLP_IO_WRITE)
        assert(!mprotect(protected_staging,protected_staging_size,PROT_NONE));
}
void *__wrap_malloc(size_t size)
{
    if (size > allocation_limit) { errno = ENOMEM; return NULL; }
    return __real_malloc(size);
}
void *__wrap_realloc(void *memory, size_t size)
{
    if (size > allocation_limit) { errno = ENOMEM; return NULL; }
    return __real_realloc(memory, size);
}
static void *test_checkpoint_alloc(size_t size)
{
    if (!checkpoint_alloc_budget) { errno = ENOMEM; return NULL; }
    if (checkpoint_alloc_budget > 0) --checkpoint_alloc_budget;
    void *p=malloc(size);if(p)checkpoint_allocations++;
    return p;
}
static void test_checkpoint_free(void *p)
{
    assert(p);checkpoint_releases++;free(p);
}

static uint32_t little32(const unsigned char *p)
{ return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24); }
/* Decode the committed zlib stream directly, without the VFS restore path.
 * Optional cache allocation failure may change compressed bytes, never files. */
static unsigned char *snapshot(const char *const paths[10],size_t *size)
{
    unsigned char headers[2][24];int bank=-1;
    for(int i=0;i<2;i++){
        int fd=__real_open(paths[i*5],O_RDONLY);
        if(fd<0)continue;
        ssize_t n=__real_read(fd,headers[i],24);assert(__real_close(fd)==0);
        if(n==24&&!memcmp(headers[i],"HLPFS01",8)&&
           (bank<0||little32(headers[i]+8)>little32(headers[bank]+8)))bank=i;
    }
    assert(bank>=0);
    unsigned char *h=headers[bank];unsigned compressed_size=little32(h+12);
    *size=little32(h+16);
    unsigned char *compressed=__real_malloc(compressed_size),*raw=__real_malloc(*size);
    assert(compressed&&raw);
    for(unsigned done=0;done<compressed_size;){
        unsigned offset=24+done,within=offset%262144,part=262144-within;
        if(part>compressed_size-done)part=compressed_size-done;
        int fd=__real_open(paths[bank*5+offset/262144],O_RDONLY);
        assert(fd>=0&&__real_lseek(fd,within,SEEK_SET)==within&&
            __real_read(fd,compressed+done,part)==part&&__real_close(fd)==0);
        done+=part;
    }
    assert(mz_crc32(mz_crc32(0,h,20),compressed,compressed_size)==little32(h+20));
    mz_ulong actual=*size;
    assert(mz_uncompress(raw,&actual,compressed,compressed_size)==MZ_OK&&actual==*size);
    free(compressed);return raw;
}

static void test_archive_cache(const char *path)
{
    int virtual_fd = open("valve/pak0.pak", O_RDONLY), real_fd = __real_open(path, O_RDONLY);
    assert(virtual_fd >= 0 && real_fd >= 0);
    unsigned char actual[65543], expected[65543];
    uint32_t before, after; uint64_t bytes;
    hlp_vfs_read_counters(&before, &bytes);
    for (unsigned i = 0; i < 16; ++i) {
        off_t at = 65536 + i * 2048;
        assert(lseek(virtual_fd, at, SEEK_SET) == at && __real_lseek(real_fd, at, SEEK_SET) == at);
        assert(read(virtual_fd, actual, 2048) == 2048 && __real_read(real_fd, expected, 2048) == 2048);
        assert(!memcmp(actual, expected, 2048));
    }
    hlp_vfs_read_counters(&after, &bytes);
    assert(after - before == 1); /* sixteen music-buffer reads, one SD request */
    const size_t amounts[] = {0, 1, 37, 2048, 32768, 65543};
    uint32_t random = 197;
    for (unsigned i = 0; i < 400; ++i) {
        random = random * 1664525u + 1013904223u;
        off_t at = random % 270000;
        size_t amount = amounts[i % 6];
        memset(actual, 0xa5, sizeof actual); memset(expected, 0xa5, sizeof expected);
        assert(lseek(virtual_fd, at, SEEK_SET) == at && __real_lseek(real_fd, at, SEEK_SET) == at);
        ssize_t got = read(virtual_fd, actual, amount), want = __real_read(real_fd, expected, amount);
        assert(got == want && !memcmp(actual, expected, sizeof actual));
    }
    assert(close(virtual_fd) == 0 && __real_close(real_fd) == 0);
    /* Remount after changing a backing fixture: cached bytes cannot outlive
     * their archive, even when the node table reuses the same address. */
    hlp_vfs_shutdown();
    real_fd = __real_open(path, O_RDWR);
    assert(real_fd >= 0 && __real_lseek(real_fd, 65536, SEEK_SET) == 65536);
    assert(__real_read(real_fd, expected, 1) == 1);
    unsigned char modified = expected[0] ^ 255;
    assert(__real_lseek(real_fd, 65536, SEEK_SET) == 65536 && __real_write(real_fd, &modified, 1) == 1);
    assert(__real_close(real_fd) == 0 && hlp_vfs_init(path, NULL) == 0);
    virtual_fd = open("valve/pak0.pak", O_RDONLY);
    assert(virtual_fd >= 0 && lseek(virtual_fd, 65536, SEEK_SET) == 65536);
    assert(read(virtual_fd, actual, 1) == 1 && actual[0] == modified && close(virtual_fd) == 0);
    puts("Archive cache: sequential request reduction, random reads, boundaries, EOF and remount passed");
}

static struct {
    int fd,active,token,reject,fail,delay,inline_complete,busy,attempts;
    uint32_t offset,length;
    void *destination;
    void (*callback)(int,int);
} dma;
static void dma_poll(void)
{
    if(!dma.active||dma.delay-->0)return;
    if(protected_staging)assert(!mprotect(protected_staging,protected_staging_size,PROT_READ|PROT_WRITE));
    if(!dma.fail){
        assert(__real_lseek(dma.fd,dma.offset,SEEK_SET)==dma.offset);
        assert(__real_read(dma.fd,dma.destination,dma.length)==dma.length);
    }
    dma.active=0;dma.callback(dma.token,dma.fail?-EIO:0);
}
static int dma_start(int slot,uint32_t offset,void *destination,uint32_t length,void (*callback)(int,int))
{
    assert(slot==4&&!dma.active&&length<=65536);
    dma.attempts++;
    if(dma.busy)return -EAGAIN;
    if(dma.reject)return -EBUSY;
    if(protected_staging)assert(!mprotect(protected_staging,protected_staging_size,PROT_NONE));
    dma.active=1;dma.token++;dma.offset=offset;dma.length=length;
    dma.destination=destination;dma.callback=callback;
    if(dma.inline_complete){dma.delay=0;dma_poll();}
    return dma.token;
}
static void test_prefetch(const char *archive)
{
    assert(!hlp_vfs_init(archive,NULL));
    dma.fd=__real_open(archive,O_RDONLY);assert(dma.fd>=0);
    unsigned char staging[65536],actual[70000],expected[70000];
    hlp_vfs_set_prefetch_io(staging,sizeof(staging),dma_start,dma_poll);
    int fd=open("valve/pak0.pak",O_RDONLY);assert(fd>=0);
    errno=ERANGE;dma.delay=3;
    hlp_vfs_prefetch_fd(fd,70000,90000);
    assert(dma.active&&errno==ERANGE&&lseek(fd,0,SEEK_CUR)==0);
    hlp_vfs_prefetch_fd(fd,170000,20000);assert(dma.offset==70000); /* no overwrite in flight */
    assert(!close(fd));fd=open("valve/pak0.pak",O_RDONLY); /* no descriptor lifetime dependency */
    assert(lseek(fd,70000,SEEK_SET)==70000&&read(fd,actual,70000)==70000&&!dma.active);
    assert(__real_lseek(dma.fd,70000,SEEK_SET)==70000&&__real_read(dma.fd,expected,70000)==70000);
    assert(!memcmp(actual,expected,70000));
    unsigned started,hits,failed;hlp_vfs_prefetch_counters(&started,&hits,&failed);
    assert(started==1&&hits==1&&!failed);
    dma.fail=1;hlp_vfs_prefetch_fd(fd,180000,40000);
    assert(lseek(fd,180000,SEEK_SET)==180000&&read(fd,actual,40000)==40000);
    assert(__real_lseek(dma.fd,180000,SEEK_SET)==180000&&__real_read(dma.fd,expected,40000)==40000);
    assert(!memcmp(actual,expected,40000));
    hlp_vfs_prefetch_counters(&started,&hits,&failed);assert(failed==1);
    dma.fail=0;dma.reject=1;hlp_vfs_prefetch_fd(fd,230000,1000);assert(!dma.active);
    dma.reject=0;dma.inline_complete=1;
    hlp_vfs_prefetch_fd(fd,240000,1000);assert(!dma.active);
    assert(lseek(fd,240000,SEEK_SET)==240000&&read(fd,actual,1000)==1000);
    assert(__real_lseek(dma.fd,240000,SEEK_SET)==240000&&__real_read(dma.fd,expected,1000)==1000);
    assert(!memcmp(actual,expected,1000));
    dma.inline_complete=0;dma.delay=3;hlp_vfs_prefetch_fd(fd,250000,1000);assert(dma.active);
    hlp_vfs_shutdown();assert(!dma.active); /* drain before node/table reuse */
    hlp_vfs_set_prefetch_io(NULL,0,NULL,NULL);
    assert(!__real_close(dma.fd)&&!hlp_vfs_init(archive,NULL));
    puts("Async archive prefetch: delayed/inline completion, busy/error fallback, bounded reads, descriptor closure and remount passed");
}

static void fill_random(unsigned char *p,size_t n,uint32_t seed)
{
    for(size_t i=0;i<n;i++){seed^=seed<<13;seed^=seed>>17;seed^=seed<<5;p[i]=(unsigned char)seed;}
}
/* Game-like data: compressible, but not trivially so. */
static void fill_level(unsigned char *p,size_t n,uint32_t seed)
{
    for(size_t i=0;i<n;i++){seed=seed*1664525u+1013904223u;p[i]=(seed>>27)<2?(unsigned char)(seed>>8):(unsigned char)(i/64);}
}
static void write_file(const char *name,const unsigned char *p,size_t n)
{
    int fd=open(name,O_CREAT|O_WRONLY|O_TRUNC,0600);
    assert(fd>=0&&write(fd,p,n)==(ssize_t)n&&!close(fd));
}
static void expect_file(const char *name,const unsigned char *p,size_t n)
{
    unsigned char *actual=malloc(n?n:1);int fd=open(name,O_RDONLY);
    assert(actual&&fd>=0&&read(fd,actual,n)==(ssize_t)n&&!memcmp(actual,p,n));
    unsigned char extra;assert(read(fd,&extra,1)==0&&!close(fd));free(actual);
}
static void store_names(char names[10][512],const char *stores[10],const char *const paths[10],const char *suffix)
{
    for(unsigned i=0;i<10;i++){
        assert(snprintf(names[i],512,"%s.%s",paths[i],suffix)<512);
        stores[i]=names[i];unlink(names[i]);
    }
}
/* Persistent files leave RAM at the checkpoint that writes them and are
 * inflated lazily from the bank; unchanged records are copied, not
 * recompressed; renames, unlinked open files, index restore and the full
 * decode fallback keep exact contents. */
static void test_incremental_cache(const char *archive,const char *const paths[10])
{
    char names[10][512];const char *stores[10];store_names(names,stores,paths,"blocks");
    assert(!hlp_vfs_init(archive,NULL));
    assert(!mkdir("valve/save",0700));
    unsigned char contents[70000];fill_random(contents,sizeof contents,197);
    write_file("valve/save/keep.sav",contents,sizeof contents);
    write_file("valve/save/update.sav",(const unsigned char *)"old",3);
    assert(hlp_vfs_writable_bytes()>=sizeof contents);
    assert(!hlp_vfs_commit(stores));
    assert(hlp_vfs_writable_bytes()==0); /* both files now live only in the bank */
    unsigned char header[24];unsigned newest=0;
    int bank=__real_open(stores[0],O_RDONLY);assert(bank>=0);
    assert(__real_read(bank,header,sizeof header)==sizeof header&&!__real_close(bank));
    assert(little32(header+12)>8192);
    uint64_t compressed,reused,next_compressed,next_reused;size_t retained,raw_size,other_size;
    hlp_vfs_checkpoint_counters(&compressed,&reused,&retained);assert(!retained);
    expect_file("valve/save/keep.sav",contents,sizeof contents);
    assert(hlp_vfs_writable_bytes()==0);
    /* A partial read inflates only a prefix; an unchanged commit copies. */
    int fd=open("valve/save/keep.sav",O_RDONLY);unsigned char bytes[32];
    assert(fd>=0&&read(fd,bytes,32)==32&&!memcmp(bytes,contents,32));
    assert(hlp_vfs_writable_bytes()<sizeof contents+65536);
    unsigned char *raw=snapshot(stores,&raw_size);
    assert(!hlp_vfs_commit(stores));
    assert(lseek(fd,69000,SEEK_SET)==69000&&read(fd,bytes,32)==32&&!memcmp(bytes,contents+69000,32)&&!close(fd));
    unsigned char *other=snapshot(stores,&other_size);
    assert(raw_size==other_size&&!memcmp(raw,other,raw_size));free(raw);free(other);
    hlp_vfs_checkpoint_counters(&next_compressed,&next_reused,&retained);
    assert(next_compressed==compressed&&next_reused-reused==raw_size-4-2*260);
    /* Rename, truncate, unlinked-open descriptors and reused node slots. */
    assert(!rename("valve/save/keep.sav","valve/save/renamed.sav"));
    fd=open("valve/save/update.sav",O_RDWR);assert(fd>=0);
    assert(!unlink("valve/save/update.sav"));
    int fresh=open("valve/save/update.sav",O_CREAT|O_WRONLY,0600);
    assert(fresh>=0&&write(fresh,"new",3)==3&&!close(fresh));
    assert(write(fd,"dead",4)==4);
    /* A banked file renamed to a scratch name must survive the next bank. */
    assert(!rename("valve/save/renamed.sav","valve/save/moved.tmp"));
    assert(!hlp_vfs_commit(stores));
    assert(!rename("valve/save/moved.tmp","valve/save/renamed.sav"));
    assert(!close(fd));
    assert(!hlp_vfs_commit(stores));
    raw=snapshot(stores,&raw_size);
    hlp_vfs_discard_checkpoint_cache();
    assert(!hlp_vfs_commit(stores));
    other=snapshot(stores,&other_size);
    assert(raw_size==other_size&&!memcmp(raw,other,raw_size));free(raw);free(other);
    /* Both banks hold a generation; the restore reads only the newest in
     * full (its stream once, for the CRC, plus its index) and the other's
     * header. */
    unsigned stream_bytes[2]={0,0},newest_bank=0;
    for(int b=0;b<2;b++){
        int f=__real_open(stores[b*5],O_RDONLY);assert(f>=0);
        assert(__real_read(f,header,24)==24&&!__real_close(f)&&!memcmp(header,"HLPFS01",8));
        stream_bytes[b]=little32(header+12);
        if(b&&little32(header+8)>newest)newest_bank=1;
        newest=little32(header+8);
    }
    size_t read_before=io_bytes[0];
    assert(!hlp_vfs_init(archive,NULL)&&!hlp_vfs_restore(stores));
    size_t restore_read=io_bytes[0]-read_before;
    assert(restore_read>=stream_bytes[newest_bank]&&restore_read<stream_bytes[newest_bank]+4096);
    assert(!hlp_vfs_checkpoint_pending()&&hlp_vfs_writable_bytes()==0); /* indexed: nothing inflated */
    expect_file("valve/save/renamed.sav",contents,sizeof contents);
    expect_file("valve/save/update.sav",(const unsigned char *)"new",3);
    /* Interrupt the next bank after its header and first 256 KiB were written.
     * The other bank must still restore the previous complete snapshot, and
     * files banked in it stay readable in this session. */
    unsigned char *noisy=malloc(400000);assert(noisy);fill_random(noisy,400000,197);
    write_file("valve/save/interrupted.sav",noisy,400000);free(noisy);
    const char *faulty[10];memcpy(faulty,stores,sizeof(faulty));
    faulty[6]="/no-such-pocket-save-test-directory/slot"; /* inactive bank 1 */
    assert(hlp_vfs_commit(faulty)<0);
    expect_file("valve/save/renamed.sav",contents,sizeof contents);
    assert(!hlp_vfs_init(archive,NULL)&&!hlp_vfs_restore(stores));
    struct stat info;assert(stat("valve/save/interrupted.sav",&info)<0&&errno==ENOENT);
    expect_file("valve/save/update.sav",(const unsigned char *)"new",3);
    /* A damaged index (outside the stream CRC) falls back to the full decode
     * of the same bank, which is then checkpointed out of RAM again. */
    assert(!hlp_vfs_commit(stores));
    bank=-1;newest=0;
    for(int b=0;b<2;b++){
        int f=__real_open(stores[b*5],O_RDONLY);if(f<0)continue;
        assert(__real_read(f,header,24)==24&&!__real_close(f));
        if(!memcmp(header,"HLPFS01",8)&&(bank<0||little32(header+8)>newest)){bank=b;newest=little32(header+8);}
    }
    assert(bank>=0);
    int f=__real_open(stores[bank*5],O_RDWR);assert(f>=0);
    assert(__real_read(f,header,24)==24);
    unsigned at=24+little32(header+12)+30;unsigned char flip;
    assert(__real_lseek(f,at,SEEK_SET)==at&&__real_read(f,&flip,1)==1);flip^=0x40;
    assert(__real_lseek(f,at,SEEK_SET)==at&&__real_write(f,&flip,1)==1&&!__real_close(f));
    assert(!hlp_vfs_init(archive,NULL)&&!hlp_vfs_restore(stores));
    assert(hlp_vfs_checkpoint_pending()&&hlp_vfs_writable_bytes()>=sizeof contents);
    expect_file("valve/save/renamed.sav",contents,sizeof contents);
    assert(!hlp_vfs_commit(stores)&&hlp_vfs_writable_bytes()==0);
    expect_file("valve/save/update.sav",(const unsigned char *)"new",3);
    for(unsigned i=0;i<10;i++)unlink(names[i]);
    puts("Checkpoint blocks: bank-only persistent files, lazy inflation, unchanged-record copies, mutations, index restore, damaged-index fallback and interrupted writes passed");
}

/* Compression in slices (autosaves): random changes to files being packed,
 * checkpoints, restores, pressure and allocation failures in between. Every
 * file must always read as a plain copy of it, and every checkpoint must hold
 * exactly the persistent ones. */
static int slices_left;
static int slice_expired(void){return --slices_left<=0;}
static void test_late_packing(const char *archive,const char *const paths[10])
{
    enum{FILES=14,CAP=90000};
    char names[10][512];const char *stores[10];store_names(names,stores,paths,"late");
    static struct {unsigned char *data;size_t size;int live;} copy[FILES],kept[FILES];
    static unsigned char block[CAP];
    char name[FILES][64];
    unsigned packed=0,commits=0,restores=0,reads=0,denied=0;
    assert(!hlp_vfs_init(archive,NULL)&&!mkdir("valve/save",0700));
    for(unsigned i=0;i<FILES;i++){
        snprintf(name[i],64,"valve/save/f%02u.%s",i,i%3==0?"sav":i%3==1?"hl1":"tmp");
        copy[i].data=calloc(1,CAP);kept[i].data=calloc(1,CAP);assert(copy[i].data&&kept[i].data);copy[i].live=kept[i].live=0;
    }
    /* Plain case first: late files stay raw, end packed, the checkpoint then
     * has nothing left to encode. */
    hlp_vfs_pack_late(1);
    fill_level(block,CAP,5);
    write_file(name[0],block,80000);write_file(name[1],block,60000);
    size_t raw=hlp_vfs_writable_bytes();assert(raw>=140000);
    hlp_vfs_pack_late(0);
    unsigned calls=0;
    do{slices_left=1;calls++;assert(calls<200);}while(hlp_vfs_pack_tick(slice_expired));
    assert(calls>=35&&hlp_vfs_writable_bytes()<raw/2);
    expect_file(name[0],block,80000);expect_file(name[1],block,60000);
    uint64_t before,after,reused;size_t retained;
    hlp_vfs_checkpoint_counters(&before,&reused,&retained);
    assert(!hlp_vfs_commit(stores));
    hlp_vfs_checkpoint_counters(&after,&reused,&retained);assert(after==before);
    memcpy(copy[0].data,block,80000);copy[0].size=80000;memcpy(copy[1].data,block,60000);copy[1].size=60000;
    copy[0].live=copy[1].live=1;
    for(unsigned i=0;i<FILES;i++)if(i%3==0){kept[i].live=copy[i].live;kept[i].size=copy[i].size;memcpy(kept[i].data,copy[i].data,CAP);}
    uint32_t r=197;
    for(unsigned step=0;step<24000;step++){
        r=r*1664525u+1013904223u;unsigned i=(r>>8)%FILES,op=(r>>16)%100,n=(r>>4)%CAP;
        hlp_vfs_pack_late((r>>28)&1);
        if(op<14){
            if(n%2)fill_random(block,n,r|1);else fill_level(block,n,r);
            write_file(name[i],block,n);memcpy(copy[i].data,block,n);copy[i].size=n;copy[i].live=1;
        }else if(op<24&&copy[i].live&&copy[i].size){
            /* Overwrite or extend in place, also while the packer is in it. */
            size_t at=(r>>7)%copy[i].size,part=1+(r>>12)%20000;if(part>CAP-at)part=CAP-at;
            fill_random(block,part,r|1);int fd=open(name[i],O_RDWR);assert(fd>=0);
            if(op%2){slices_left=3;(void)hlp_vfs_pack_tick(slice_expired);}
            assert(lseek(fd,at,SEEK_SET)==(off_t)at&&write(fd,block,part)==(ssize_t)part&&!close(fd));
            memcpy(copy[i].data+at,block,part);if(at+part>copy[i].size)copy[i].size=at+part;
        }else if(op<27&&copy[i].live){assert(!unlink(name[i]));copy[i].live=0;}
        else if(op<30&&copy[i].live){
            unsigned j=(r>>20)%FILES;if(j==i)continue;
            assert(!rename(name[i],name[j]));
            memcpy(copy[j].data,copy[i].data,copy[i].size);copy[j].size=copy[i].size;copy[j].live=1;copy[i].live=0;
        }else if(op<44&&copy[i].live){expect_file(name[i],copy[i].data,copy[i].size);reads++;}
        else if(op<46){hlp_vfs_discard_checkpoint_cache();}
        else if(op<48){hlp_vfs_pack_finish();}
        else if(op<50){
            checkpoint_alloc_budget=(r>>13)%4;slices_left=40;
            if(!hlp_vfs_pack_tick(slice_expired))denied++;
            checkpoint_alloc_budget=-1;
        }else if(op==50){
            /* 5 files of random data fit a bank. */
            assert(!hlp_vfs_commit(stores));commits++;
            for(unsigned k=0;k<FILES;k+=3){kept[k].live=copy[k].live;kept[k].size=copy[k].size;memcpy(kept[k].data,copy[k].data,copy[k].size);}
        }else if(op==51&&(r>>21)%6==0){
            /* Power off: what returns is the last checkpoint. */
            assert(!hlp_vfs_init(archive,NULL)&&!hlp_vfs_restore(stores));restores++;
            struct stat st;if(stat("valve/save",&st))assert(!mkdir("valve/save",0700));
            for(unsigned k=0;k<FILES;k++){
                copy[k].live=k%3==0&&kept[k].live;
                if(copy[k].live){copy[k].size=kept[k].size;memcpy(copy[k].data,kept[k].data,kept[k].size);expect_file(name[k],copy[k].data,copy[k].size);}
                else assert(stat(name[k],&st)<0);
            }
        }else{slices_left=1+(r>>9)%6;if(hlp_vfs_pack_tick(slice_expired))packed++;}
    }
    for(unsigned i=0;i<FILES;i++){if(copy[i].live)expect_file(name[i],copy[i].data,copy[i].size);}
    hlp_vfs_pack_late(0);
    assert(packed>5000&&commits>100&&restores>20&&reads>1000&&denied>50);
    for(unsigned i=0;i<FILES;i++){free(copy[i].data);free(kept[i].data);}
    hlp_vfs_shutdown();assert(checkpoint_allocations==checkpoint_releases);
    for(unsigned i=0;i<10;i++)unlink(names[i]);
    printf("Background compression: %u slices, %u checkpoints, %u restarts and %u reads between random changes, no leak, passed\n",packed,commits,restores,reads);
}

/* A full bank: older automatic saves make room, oldest first; saves the player
 * named, the current ones and open files stay, and both banks stay valid. */
static void test_full_bank(const char *archive,const char *const paths[10])
{
    char names[10][512];const char *stores[10];store_names(names,stores,paths,"full");
    static unsigned char data[6][330000];
    static const char *const file[6]={"valve/save/autosave.sav","valve/save/autosave01.sav","valve/save/autosave02.sav",
        "valve/save/save000.sav","valve/save/quick01.sav","valve/save/autosave1x.sav"};
    for(unsigned i=0;i<6;i++)fill_random(data[i],sizeof data[i],i+7);
    assert(!hlp_vfs_init(archive,NULL)&&!mkdir("valve/save",0700));
    for(unsigned i=0;i<4;i++)write_file(file[i],data[i],300000);
    write_file("valve/save/autosave02.bmp",data[4],3000);
    assert(!hlp_vfs_commit(stores));
    size_t size,again;unsigned char *before=snapshot(stores,&size);
    write_file("valve/save/save001.sav",data[4],330000);
    assert(hlp_vfs_commit(stores)<0&&errno==ENOSPC);
    unsigned char *after=snapshot(stores,&again);assert(size==again&&!memcmp(before,after,size));free(after);free(before);
    struct stat st;
    assert(hlp_vfs_drop_aged_save()==1&&stat(file[2],&st)<0&&stat("valve/save/autosave02.bmp",&st)<0);
    assert(!hlp_vfs_commit(stores));
    write_file(file[5],data[5],1000);write_file(file[4],data[5],1000);
    int open_one=open(file[1],O_RDONLY);assert(open_one>=0);
    assert(hlp_vfs_drop_aged_save()==1&&stat(file[4],&st)<0&&!stat(file[1],&st)); /* in use: quick01 goes */
    assert(!hlp_vfs_drop_aged_save()&&!close(open_one));
    assert(hlp_vfs_drop_aged_save()==1&&stat(file[1],&st)<0&&!hlp_vfs_drop_aged_save());
    assert(!hlp_vfs_commit(stores)&&!hlp_vfs_init(archive,NULL)&&!hlp_vfs_restore(stores));
    expect_file(file[0],data[0],300000);expect_file(file[3],data[3],300000);expect_file(file[5],data[5],1000);
    expect_file("valve/save/save001.sav",data[4],330000);assert(stat(file[1],&st)<0);
    hlp_vfs_shutdown();for(unsigned i=0;i<10;i++)unlink(names[i]);
    puts("Full save memory: oldest automatic saves go first, named and open ones stay, both banks stay valid passed");
}

/* A long session: many level transitions, revisits and saves. RAM holds the
 * packed transitions and open files, never every save; nothing hits a cap. */
static void test_long_session(const char *archive,const char *const paths[10])
{
    char names[10][512];const char *stores[10];store_names(names,stores,paths,"session");
    assert(!hlp_vfs_init(archive,NULL)&&!hlp_vfs_restore(stores));
    assert(!mkdir("valve/save",0700));
    enum{LEVELS=12,TRANSITIONS=120};
    static unsigned char level[LEVELS][3][64000];static size_t level_size[LEVELS][3];
    size_t peak=0,raw_total=0;unsigned saves=0;char name[64];
    for(unsigned t=0;t<TRANSITIONS;t++){
        unsigned map=(t*7)%LEVELS;
        for(unsigned k=0;k<3;k++){
            size_t n=k==0?30000+(t*977)%34000:k==1?2000+(t*131)%8000:300;
            fill_level(level[map][k],n,t*3+k+1);level_size[map][k]=n;raw_total+=n;
            snprintf(name,sizeof name,"valve/save/map%02u.hl%u",map,k+1);
            write_file(name,level[map][k],n);
        }
        unsigned back=(t*5+3)%LEVELS; /* revisit: LoadGameState reads all three */
        for(unsigned k=0;k<3&&level_size[back][0];k++){
            snprintf(name,sizeof name,"valve/save/map%02u.hl%u",back,k+1);
            expect_file(name,level[back][k],level_size[back][k]);
        }
        if(t%12==11){
            /* SaveGameSlot: header, then every transition file (DirectoryCopy). */
            snprintf(name,sizeof name,"valve/save/slot%u.sav",saves++%5);
            int fd=open(name,O_CREAT|O_WRONLY|O_TRUNC,0600);assert(fd>=0);
            for(unsigned m=0;m<LEVELS;m++)for(unsigned k=0;k<3;k++)if(level_size[m][k]){
                char hl[64];snprintf(hl,sizeof hl,"valve/save/map%02u.hl%u",m,k+1);
                unsigned char *copy=malloc(level_size[m][k]);int in=open(hl,O_RDONLY);
                assert(copy&&in>=0&&read(in,copy,level_size[m][k])==(ssize_t)level_size[m][k]&&!close(in));
                assert(write(fd,copy,level_size[m][k])==(ssize_t)level_size[m][k]);free(copy);
            }
            assert(!close(fd));
            if(hlp_vfs_writable_bytes()>peak)peak=hlp_vfs_writable_bytes();
            if(hlp_vfs_commit(stores)){perror("long session commit");assert(0);}
        }
        if(hlp_vfs_writable_bytes()>peak)peak=hlp_vfs_writable_bytes();
    }
    size_t live=0;
    for(unsigned m=0;m<LEVELS;m++)for(unsigned k=0;k<3;k++)live+=level_size[m][k];
    /* Earlier cores held everything raw: the transitions plus five saves of
     * the same size (about 3.6 MB here). */
    assert(live>500000&&peak<1300000&&hlp_vfs_writable_bytes()<live/3);
    for(unsigned m=0;m<LEVELS;m++)for(unsigned k=0;k<3;k++){
        snprintf(name,sizeof name,"valve/save/map%02u.hl%u",m,k+1);expect_file(name,level[m][k],level_size[m][k]);
    }
    struct stat info;assert(!stat("valve/save/slot4.sav",&info)&&info.st_size>500000);
    assert(!hlp_vfs_init(archive,NULL)&&!hlp_vfs_restore(stores)&&hlp_vfs_writable_bytes()==0);
    assert(!stat("valve/save/slot0.sav",&info)&&stat("valve/save/map00.hl1",&info)<0);
    printf("Long session: %u transitions, %u saves, %zu KiB raw written, peak writable RAM %zu KiB, live transition files %zu KiB raw passed\n",
           TRANSITIONS,saves,raw_total/1024,peak/1024,live/1024);
    for(unsigned i=0;i<10;i++)unlink(names[i]);
}

/* Memory pressure: without a compressor, closed files simply stay raw and
 * writes still succeed; the checkpoint fails cleanly and succeeds later.
 * More than the old 4 MiB of writable data no longer fails any write. */
static void test_cap_pressure(const char *archive,const char *const paths[10])
{
    char names[10][512];const char *stores[10];store_names(names,stores,paths,"pressure");
    assert(!hlp_vfs_init(archive,NULL)&&!hlp_vfs_restore(stores));
    assert(!mkdir("valve/save",0700));
    static unsigned char data[700000];fill_level(data,sizeof data,5);
    allocation_limit=16*1024; /* pages and chunks only */
    write_file("valve/save/a.hl1",data,sizeof data);
    assert(hlp_vfs_writable_bytes()>=sizeof data); /* stayed raw: no compressor */
    write_file("valve/save/first.sav",data,sizeof data);
    assert(hlp_vfs_commit(stores)<0&&errno==ENOMEM&&hlp_vfs_checkpoint_pending());
    allocation_limit=SIZE_MAX;
    assert(!hlp_vfs_commit(stores));
    expect_file("valve/save/first.sav",data,sizeof data);
    expect_file("valve/save/a.hl1",data,sizeof data);
    for(unsigned i=0;i<8;i++){
        char name[64];snprintf(name,sizeof name,"valve/save/big%u.hl1",i);
        write_file(name,data,sizeof data);
    }
    assert(hlp_vfs_writable_bytes()<2*1024*1024); /* 6.3 MB written, packed */
    for(unsigned i=0;i<8;i++){char name[64];snprintf(name,sizeof name,"valve/save/big%u.hl1",i);expect_file(name,data,sizeof data);}
    /* A failing compressed-output allocation mid-pack keeps the file raw. */
    int fd=open("valve/save/late.hl2",O_CREAT|O_WRONLY,0600);
    assert(fd>=0&&write(fd,data,sizeof data)==(ssize_t)sizeof data);
    size_t before=hlp_vfs_writable_bytes();
    checkpoint_alloc_budget=3; /* the compressor and two output chunks */
    assert(!close(fd));
    checkpoint_alloc_budget=-1;
    assert(hlp_vfs_writable_bytes()==before); /* kept raw, nothing leaked */
    expect_file("valve/save/late.hl2",data,sizeof data);
    puts("Writable pressure: raw fallback without a compressor, failed then successful checkpoint, more than 4 MiB of transitions passed");
    for(unsigned i=0;i<10;i++)unlink(names[i]);
}

/* A commit that wrote everything but its final header (power lost before the
 * last bank write) must leave the previous generation selected. */
static void test_interrupted_header(const char *archive,const char *const paths[10])
{
    char names[10][512];const char *stores[10];store_names(names,stores,paths,"header");
    assert(!hlp_vfs_init(archive,NULL)&&!hlp_vfs_restore(stores));
    assert(!mkdir("valve/save",0700));
    static unsigned char one[200000],two[300000];fill_level(one,sizeof one,1);fill_level(two,sizeof two,2);
    write_file("valve/save/a.sav",one,sizeof one);assert(!hlp_vfs_commit(stores));
    write_file("valve/save/a.sav",two,sizeof two);
    write_file("valve/save/b.sav",two,sizeof two);assert(!hlp_vfs_commit(stores));
    /* Bank 1 now holds the newest generation: forget its final header. */
    int f=__real_open(stores[5],O_RDWR);assert(f>=0);
    unsigned char zero[24]={0};assert(__real_write(f,zero,24)==24&&!__real_close(f));
    assert(!hlp_vfs_init(archive,NULL)&&!hlp_vfs_restore(stores));
    expect_file("valve/save/a.sav",one,sizeof one);
    struct stat info;assert(stat("valve/save/b.sav",&info)<0);
    /* The next commit outranks and replaces the unfinished bank. */
    write_file("valve/save/c.sav",two,1000);assert(!hlp_vfs_commit(stores));
    assert(!hlp_vfs_init(archive,NULL)&&!hlp_vfs_restore(stores));
    expect_file("valve/save/a.sav",one,sizeof one);expect_file("valve/save/c.sav",two,1000);
    puts("Interrupted commit before the final header: previous generation restored, next commit outranks it passed");
    for(unsigned i=0;i<10;i++)unlink(names[i]);
}

/* Banks written by earlier cores (one zlib stream, no index) load unchanged,
 * then move out of RAM with the next checkpoint. */
static void write_bank(const char *const stores[10], int bank, uint32_t generation_number,
                       const unsigned char *raw, size_t raw_size);
static void test_old_format_bank(const char *archive,const char *const paths[10])
{
    char names[10][512];const char *stores[10];store_names(names,stores,paths,"oldbank");
    static unsigned char save[150000],raw[4+2*260+150000+16];fill_level(save,sizeof save,9);
    size_t n=0;raw[0]=2;raw[1]=raw[2]=raw[3]=0;n=4;
    memset(raw+n,0,260);strcpy((char *)raw+n,"/valve/config.cfg");raw[n+256]=16;n+=260;
    memcpy(raw+n,"volume 0.25 old\n",16);n+=16;
    memset(raw+n,0,260);strcpy((char *)raw+n,"/valve/save/old.sav");
    raw[n+256]=(unsigned char)sizeof save;raw[n+257]=(unsigned char)(sizeof save>>8);raw[n+258]=(unsigned char)(sizeof save>>16);n+=260;
    memcpy(raw+n,save,sizeof save);n+=sizeof save;
    write_bank(stores,0,41,raw,n);
    assert(!hlp_vfs_init(archive,NULL)&&!hlp_vfs_restore(stores));
    assert(hlp_vfs_checkpoint_pending()&&hlp_vfs_writable_bytes()>=sizeof save);
    expect_file("valve/save/old.sav",save,sizeof save);
    expect_file("valve/config.cfg",(const unsigned char *)"volume 0.25 old\n",16);
    assert(!hlp_vfs_commit(stores)&&hlp_vfs_writable_bytes()==0);
    size_t size;unsigned char *decoded=snapshot(stores,&size);
    assert(size==n&&!memcmp(decoded,raw,n));free(decoded); /* identical records */
    assert(!hlp_vfs_init(archive,NULL)&&!hlp_vfs_restore(stores)&&!hlp_vfs_checkpoint_pending());
    expect_file("valve/save/old.sav",save,sizeof save);
    puts("Old-format bank: decoded restore, identical records after migration, indexed restore passed");
    for(unsigned i=0;i<10;i++)unlink(names[i]);
}

static void test_prefetch_queue(const char *archive)
{
    assert(!hlp_vfs_init(archive,NULL));
    dma.fd=__real_open(archive,O_RDONLY);assert(dma.fd>=0);
    static unsigned char staging[4*65536];
    unsigned char actual[10000],expected[10000];
    hlp_vfs_set_prefetch_io(staging,sizeof staging,dma_start,dma_poll);
    int fd=open("valve/pak0.pak",O_RDONLY);assert(fd>=0);
    unsigned at[]={70000,120000,170000,220000};
    dma.delay=100;
    for(unsigned i=0;i<4;i++)hlp_vfs_prefetch_fd(fd,at[i],10000);
    assert(dma.active&&dma.offset==at[0]);
    /* Duplicate hints and closed descriptors must not duplicate transfers. */
    for(unsigned i=0;i<4;i++)hlp_vfs_prefetch_fd(fd,at[i]+100,100);
    assert(!close(fd));fd=open("valve/pak0.pak",O_RDONLY);assert(fd>=0);
    dma.delay=0;
    for(unsigned i=0;i<8;i++)hlp_vfs_prefetch_tick();
    unsigned started,hits,failed;
    hlp_vfs_prefetch_counters(&started,&hits,&failed);
    assert(started==4&&!hits&&!failed&&!dma.active);
    const unsigned order[]={2,0,3,1};
    for(unsigned i=0;i<4;i++){
        unsigned offset=at[order[i]];
        assert(lseek(fd,offset,SEEK_SET)==offset&&read(fd,actual,sizeof actual)==sizeof actual);
        assert(__real_lseek(dma.fd,offset,SEEK_SET)==offset&&__real_read(dma.fd,expected,sizeof expected)==sizeof expected);
        assert(!memcmp(actual,expected,sizeof actual));
    }
    hlp_vfs_prefetch_counters(&started,&hits,&failed);assert(started==4&&hits==4&&!failed);
    /* A demand miss drains only the active request, leaving later hints for
     * the next frame. Rejection/error cannot prevent that queue progressing. */
    dma.delay=100;hlp_vfs_prefetch_fd(fd,250000,1000);
    hlp_vfs_prefetch_fd(fd,252000,1000);hlp_vfs_prefetch_fd(fd,254000,1000);
    assert(dma.active&&dma.offset==250000);
    assert(lseek(fd,150000,SEEK_SET)==150000&&read(fd,actual,sizeof actual)==sizeof actual);
    assert(!dma.active);
    dma.reject=1;hlp_vfs_prefetch_tick();assert(!dma.active);
    dma.reject=0;dma.fail=1;dma.delay=0;
    hlp_vfs_prefetch_tick();hlp_vfs_prefetch_tick();assert(!dma.active);
    hlp_vfs_prefetch_counters(&started,&hits,&failed);assert(started==6&&failed==1);
    dma.fail=0;dma.delay=100;
    hlp_vfs_prefetch_fd(fd,255000,1000);hlp_vfs_prefetch_fd(fd,257000,1000);
    assert(dma.active);
    hlp_vfs_shutdown();assert(!dma.active);
    int token=dma.token;
    for(unsigned i=0;i<8;i++)hlp_vfs_prefetch_tick();
    assert(dma.token==token); /* no queued reads may outlive the archive */
    hlp_vfs_set_prefetch_io(NULL,0,NULL,NULL);
    assert(!__real_close(dma.fd)&&!hlp_vfs_init(archive,NULL));
    puts("Async lookahead queue: four resident ranges, duplicate hints, out-of-order demand, errors and shutdown passed");
}

static size_t warm_used,warm_peak;
static unsigned warm_allocations,warm_releases;
static int warm_fail;
static void *warm_allocate(size_t bytes)
{
    if(warm_fail)return NULL;
    size_t *p=malloc(sizeof *p+bytes);assert(p);*p=bytes;
    warm_used+=bytes;if(warm_used>warm_peak)warm_peak=warm_used;
    assert(warm_used<=256*1024);warm_allocations++;
    return p+1;
}
static void warm_release(void *memory)
{
    size_t *p=(size_t *)memory-1;assert(warm_used>=*p);warm_used-=*p;
    warm_releases++;free(p);
}
static void verify_archive_read(int fd,unsigned offset,unsigned length)
{
    unsigned char *actual=malloc(length),*expected=malloc(length);assert(actual&&expected);
    assert(lseek(fd,offset,SEEK_SET)==offset&&read(fd,actual,length)==length);
    assert(__real_lseek(dma.fd,offset,SEEK_SET)==offset&&__real_read(dma.fd,expected,length)==length);
    assert(!memcmp(actual,expected,length));free(actual);free(expected);
}
static void test_async_warming(const char *archive)
{
    assert(!hlp_vfs_init(archive,NULL));
    dma.fd=__real_open(archive,O_RDONLY);assert(dma.fd>=0);
    protected_staging_size=4*65536;
    protected_staging=mmap(NULL,protected_staging_size,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    assert(protected_staging!=MAP_FAILED);
    hlp_vfs_set_prefetch_io(protected_staging,protected_staging_size,dma_start,dma_poll);
    hlp_vfs_set_warm_allocator(warm_allocate,warm_release);
    int fd=open("valve/pak0.pak",O_RDONLY);assert(fd>=0);
    /* Busy is a deferral, not a failed read. A tick attempts only once and
     * keeps the queue alive; cancellation still discards it without I/O. */
    dma.busy=1;int attempts=dma.attempts;
    hlp_vfs_warm_fd(fd,70000,8000);
    assert(!dma.active&&dma.attempts==attempts+1&&!hlp_vfs_prefetch_idle());
    hlp_vfs_prefetch_tick();assert(dma.attempts==attempts+2&&!dma.active);
    dma.busy=0;dma.delay=0;hlp_vfs_prefetch_tick();assert(dma.active&&dma.offset==70000);
    errno=ERANGE;assert(hlp_vfs_ready_fd(fd,70000,8000)==1&&errno==ERANGE);
    verify_archive_read(fd,70000,8000);
    hlp_vfs_set_prefetch_io(protected_staging,protected_staging_size,dma_start,dma_poll);
    dma.delay=100;errno=ERANGE;hlp_vfs_warm_fd(fd,40000,180000);
    assert(dma.active&&errno==ERANGE&&!warm_used);
    int poll_budget=dma.delay;
    assert(hlp_vfs_ready_fd(fd,40000,180000)==0&&dma.active&&dma.delay==poll_budget-1);
    assert(hlp_vfs_ready_fd(fd,40000,262145)==-1);
    assert(!close(fd));fd=open("valve/pak0.pak",O_RDONLY);assert(fd>=0);
    hlp_vfs_prefetch_frame();assert(dma.active&&!warm_used); /* no wait */
    dma.delay=0;
    unsigned complete,hits,copied,pressure,previous=0,started,raw_hits,failed;
    for(unsigned frame=0;frame<20;frame++){
        hlp_vfs_prefetch_frame();
        for(unsigned tick=0;tick<12;tick++)hlp_vfs_prefetch_tick();
        hlp_vfs_warm_counters(&complete,&hits,&copied,&pressure);
        assert(copied-previous<=16384);previous=copied;
    }
    hlp_vfs_prefetch_counters(&started,&raw_hits,&failed);
    assert(complete==1&&copied==180000&&!pressure&&started==3&&!failed&&warm_used==180000);
    /* Repeated hints to a completed CPU asset never reread staging. */
    for(unsigned i=0;i<12;i++)hlp_vfs_warm_fd(fd,40000,180000);
    hlp_vfs_prefetch_counters(&started,&raw_hits,&failed);assert(started==3);
    dma.delay=100;hlp_vfs_prefetch_fd(fd,250000,1000);assert(dma.active);
    int delay=dma.delay;
    assert(hlp_vfs_ready_fd(fd,40000,180000)==1&&dma.active&&dma.delay==delay-1);
    delay=dma.delay;
    verify_archive_read(fd,40000,180000);
    assert(dma.active&&dma.delay==delay&&!warm_used); /* CPU hit during DMA */
    /* Every CRAM range is inaccessible during DMA, not just its destination.
     * mprotect makes a missing wait crash even for a different ready slot. */
    dma.delay=3;verify_archive_read(fd,40000,1000);assert(!dma.active);

    hlp_vfs_set_prefetch_io(protected_staging,protected_staging_size,dma_start,dma_poll);
    dma.delay=0;hlp_vfs_warm_fd(fd,90000,90000);hlp_vfs_prefetch_frame();
    assert(warm_used==90000);
    dma.delay=100;hlp_vfs_prefetch_fd(fd,250000,1000);assert(!dma.active);
    delay=dma.delay;verify_archive_read(fd,90000,8000);assert(!dma.active&&dma.delay==delay);
    /* The uncopied CRAM tail stays readable: queued unrelated DMA cannot
     * turn an already-completed read into a new wait. */
    unsigned waits=io_calls[HLP_IO_DMA_WAIT];
    verify_archive_read(fd,98000,50000);
    assert(!dma.active&&dma.delay==delay&&io_calls[HLP_IO_DMA_WAIT]==waits);
    dma.delay=0;verify_archive_read(fd,90000,90000);assert(!warm_used);
    puts("SD scheduling: retry busy once per tick, readiness without waiting, completed staging retained before new DMA passed");

    /* A page already in CPU memory can be warmed without requesting DMA. */
    hlp_vfs_set_prefetch_io(protected_staging,protected_staging_size,dma_start,dma_poll);
    verify_archive_read(fd,230000,1);
    hlp_vfs_warm_fd(fd,230000,4000);hlp_vfs_prefetch_frame();
    hlp_vfs_prefetch_counters(&started,&raw_hits,&failed);assert(!started&&warm_used==4000);
    dma.delay=100;hlp_vfs_prefetch_fd(fd,50000,1000);delay=dma.delay;
    verify_archive_read(fd,230000,4000);assert(dma.active&&dma.delay==delay&&!warm_used);
    /* Reclamation cancels queued work but never frees an active DMA target. */
    hlp_vfs_warm_fd(fd,130000,70000);hlp_vfs_warm_fd(fd,170000,70000);
    hlp_vfs_prefetch_cancel();dma.delay=0;hlp_vfs_prefetch_tick();assert(!dma.active&&!warm_used);
    int token=dma.token;for(unsigned i=0;i<8;i++)hlp_vfs_prefetch_frame();assert(dma.token==token);

    /* Optional allocation and asynchronous transfer failures retain correct
     * demand reads; neither exposes uninitialized or partial asset data. */
    hlp_vfs_set_prefetch_io(protected_staging,protected_staging_size,dma_start,dma_poll);
    warm_fail=1;hlp_vfs_warm_fd(fd,110000,50000);hlp_vfs_prefetch_frame();
    hlp_vfs_warm_counters(&complete,&hits,&copied,&pressure);assert(pressure&&!warm_used);
    verify_archive_read(fd,110000,50000);warm_fail=0;
    hlp_vfs_set_prefetch_io(protected_staging,protected_staging_size,dma_start,dma_poll);
    dma.fail=1;hlp_vfs_warm_fd(fd,30000,50000);hlp_vfs_prefetch_frame();
    token=dma.token;
    for(unsigned i=0;i<8;i++)hlp_vfs_prefetch_frame();
    assert(!warm_used&&!dma.active&&token==dma.token); /* no speculative retry loop */
    dma.fail=0;verify_archive_read(fd,30000,50000);
    /* Keep common effects across unrelated speech lookahead. Their CPU
     * bytes must be usable without taking CRAM ownership from another DMA. */
    hlp_vfs_shutdown();assert(!warm_used&&!dma.active);
    assert(!hlp_vfs_init(archive,NULL));fd=open("valve/pak0.pak",O_RDONLY);assert(fd>=0);
    hlp_vfs_set_prefetch_io(protected_staging,protected_staging_size,dma_start,dma_poll);
    for(unsigned i=0;i<9;i++){
        hlp_vfs_warm_common_fd(fd,40000+i*3000,2000);
        hlp_vfs_prefetch_frame();hlp_vfs_prefetch_tick();
    }
    assert(!warm_used); /* common storage reuses an existing archive page */
    token=dma.token;
    hlp_vfs_warm_common_fd(fd,85000,2000); /* descriptor limit */
    hlp_vfs_prefetch_frame();assert(dma.token==token&&!warm_used);
    /* Ordinary archive misses must never select the page holding common
     * bytes, even after repeatedly wrapping the remaining page cache. */
    const unsigned churn[]={0,100000,140000,180000,220000};
    for(unsigned i=0;i<15;i++)verify_archive_read(fd,churn[i%5],37);
    for(unsigned i=0;i<12;i++){
        hlp_vfs_warm_fd(fd,100000+i*5000,6000);
        hlp_vfs_prefetch_frame();hlp_vfs_prefetch_tick();
    }
    size_t kept=warm_used;
    dma.delay=100;hlp_vfs_prefetch_fd(fd,240000,1000);assert(dma.active);
    delay=dma.delay;
    uint32_t reads_before,reads_after;uint64_t read_bytes;
    hlp_vfs_read_counters(&reads_before,&read_bytes);
    for(unsigned i=0;i<9;i++)verify_archive_read(fd,40000+i*3000,2000);
    hlp_vfs_read_counters(&reads_after,&read_bytes);
    assert(reads_after==reads_before&&dma.active&&dma.delay==delay&&warm_used==kept);
    assert(hlp_vfs_reclaim_warm(0));hlp_vfs_reclaim_warm(1);assert(!warm_used&&dma.active);
    dma.delay=0;hlp_vfs_prefetch_tick();assert(!dma.active);

    /* Common ranges share, rather than enlarge, the global memory budget. */
    hlp_vfs_set_prefetch_io(protected_staging,protected_staging_size,dma_start,dma_poll);
    hlp_vfs_warm_common_fd(fd,40000,32768);
    for(unsigned i=0;i<4;i++)hlp_vfs_prefetch_frame();
    assert(!warm_used);
    token=dma.token;hlp_vfs_warm_common_fd(fd,80000,1);
    hlp_vfs_prefetch_frame();assert(dma.token==token&&!warm_used);
    hlp_vfs_warm_fd(fd,10000,250000); /* too large to keep alongside common */
    for(unsigned i=0;i<4;i++)hlp_vfs_prefetch_frame();
    assert(!warm_used);
    for(unsigned i=0;i<4;i++){
        hlp_vfs_warm_fd(fd,90000+i*20000,60000);
        for(unsigned j=0;j<5;j++)hlp_vfs_prefetch_frame();
    }
    assert(warm_used+32768<=256*1024);
    hlp_vfs_reclaim_warm(1);assert(!warm_used);
    hlp_vfs_read_counters(&reads_before,&read_bytes);
    verify_archive_read(fd,40000,32768);
    hlp_vfs_read_counters(&reads_after,&read_bytes);assert(reads_before==reads_after);
    hlp_vfs_prefetch_cancel();
    assert(!warm_used);
    warm_fail=1;hlp_vfs_warm_common_fd(fd,50000,1152);hlp_vfs_prefetch_frame();
    assert(!warm_used);warm_fail=0;verify_archive_read(fd,50000,1152);
    puts("Common asset warming: nine ranges, reused 32 KiB archive page, transient eviction isolation, protected-DMA hits and heap reclaim survival passed");
    for(unsigned i=0;i<6;i++){
        hlp_vfs_warm_fd(fd,50000+i*12000,70000);
        hlp_vfs_prefetch_frame();hlp_vfs_prefetch_tick();
    }
    assert(warm_peak<=256*1024);
    hlp_vfs_shutdown();assert(!dma.active&&!warm_used&&warm_allocations==warm_releases);
    token=dma.token;for(unsigned i=0;i<8;i++)hlp_vfs_prefetch_frame();assert(dma.token==token);
    hlp_vfs_set_prefetch_io(NULL,0,NULL,NULL);hlp_vfs_set_warm_allocator(NULL,NULL);
    assert(!munmap(protected_staging,protected_staging_size));protected_staging=NULL;
    assert(!__real_close(dma.fd)&&!hlp_vfs_init(archive,NULL));
    puts("Async asset warming: protected CRAM ownership, delayed DMA overlap, 16 KiB frame budget, 256 KiB cap, multichunk reads, pressure and lifetime fallback passed");
}

static void test_save_prefetch(const char *archive,const char *const paths[10])
{
    char names[10][512];const char *stores[10],*broken[10];
    for(unsigned i=0;i<10;i++){
        assert(snprintf(names[i],sizeof names[i],"%s.cram",paths[i])<(int)sizeof names[i]);
        stores[i]=names[i];broken[i]="/no-such-pocket-save-test-directory/slot";
    }
    protected_staging_size=4*65536;
    protected_staging=mmap(NULL,protected_staging_size,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    assert(protected_staging!=MAP_FAILED);
    for(unsigned mode=0;mode<4;mode++){
        assert(!hlp_vfs_init(archive,NULL));
        dma.fd=__real_open(archive,O_RDONLY);assert(dma.fd>=0);
        hlp_vfs_set_prefetch_io(protected_staging,protected_staging_size,dma_start,dma_poll);
        hlp_vfs_set_warm_allocator(warm_allocate,warm_release);
        int fd=open("valve/pak0.pak",O_RDONLY);assert(fd>=0);
        /* Retain a completed common asset in SDRAM and an unfinished large
         * asset in CRAM. The latter may already have a copied CPU prefix. */
        dma.delay=0;hlp_vfs_warm_common_fd(fd,5000,2000);hlp_vfs_prefetch_frame();
        assert(hlp_vfs_ready_fd(fd,5000,2000)==1);
        hlp_vfs_prefetch_frame(); /* reset the per-frame copy budget */
        dma.delay=0;hlp_vfs_warm_fd(fd,90000,90000);
        if(mode!=1)hlp_vfs_prefetch_frame(); /* mode 1 saves with DMA pending */
        unsigned complete,hits,copied,pressure;
        hlp_vfs_warm_counters(&complete,&hits,&copied,&pressure);
        unsigned before=copied;int token=dma.token;
        if(mode!=2){
            assert(!mkdir("valve/save",0700));
            int save=open("valve/save/cram.sav",O_CREAT|O_WRONLY,0600);
            assert(save>=0&&write(save,"checkpoint",10)==10&&!close(save));
        }
        protect_after_nv_io=1;
        int result=mode==2?hlp_vfs_restore(stores):hlp_vfs_commit(mode==3?broken:stores);
        protect_after_nv_io=0;
        assert(mode==3?result<0:result==0);
        assert(!dma.active&&dma.token==token);
        /* The save must preserve completed CPU bytes without rereading them,
         * but must stop advertising the now-inaccessible CRAM tail. */
        assert(hlp_vfs_ready_fd(fd,5000,2000)==1);
        verify_archive_read(fd,5000,2000);
        assert(hlp_vfs_ready_fd(fd,130000,8000)==0);
        hlp_vfs_prefetch_frame(); /* old code faults here after save-close */
        for(unsigned i=0;i<30&&!hlp_vfs_prefetch_idle();i++)hlp_vfs_prefetch_frame();
        assert(hlp_vfs_ready_fd(fd,90000,90000)==1);
        hlp_vfs_warm_counters(&complete,&hits,&copied,&pressure);
        assert(copied-before<=90000); /* already copied prefix was retained */
        verify_archive_read(fd,90000,90000);
        assert(!close(fd));
        hlp_vfs_set_prefetch_io(NULL,0,NULL,NULL);hlp_vfs_set_warm_allocator(NULL,NULL);
        assert(!__real_close(dma.fd));hlp_vfs_shutdown();
    }
    assert(!munmap(protected_staging,protected_staging_size));protected_staging=NULL;
    assert(!hlp_vfs_init(archive,NULL));
    puts("Save/prefetch ownership: partial and pending DMA, read-only restore, failed commit, CPU cache retention and resumed warming passed");
}

static void put_le32(unsigned char *p, uint32_t n)
{ for (unsigned i = 0; i < 4; ++i) p[i] = (unsigned char)(n >> (8 * i)); }
static size_t snapshot_one(unsigned char *raw, const char *name, const char *text)
{
    size_t length = strlen(text);
    memset(raw, 0, 4 + 256 + 4);
    put_le32(raw, 1);
    strcpy((char *)raw + 4, name);
    put_le32(raw + 4 + 256, (uint32_t)length);
    memcpy(raw + 4 + 256 + 4, text, length);
    return 4 + 256 + 4 + length;
}
static void write_bank(const char *const stores[10], int bank, uint32_t generation_number,
                       const unsigned char *raw, size_t raw_size)
{
    mz_ulong packed = mz_compressBound(raw_size);
    unsigned char *data = malloc(24 + packed);
    assert(data && mz_compress2(data + 24, &packed, raw, raw_size, 1) == MZ_OK && 24 + packed <= 262144);
    memcpy(data, "HLPFS01", 8);
    put_le32(data + 8, generation_number);
    put_le32(data + 12, (uint32_t)packed);
    put_le32(data + 16, (uint32_t)raw_size);
    put_le32(data + 20, (uint32_t)mz_crc32(mz_crc32(0, data, 20), data + 24, packed));
    int fd = __real_open(stores[bank * 5], O_RDWR | O_CREAT | O_TRUNC, 0600);
    assert(fd >= 0 && __real_write(fd, data, 24 + packed) == (ssize_t)(24 + packed) && __real_close(fd) == 0);
    free(data);
}
/* Every byte of both banks' slot files, to show a checkpoint left them alone. */
static unsigned char *slot_bytes(const char *const stores[10], size_t *size)
{
    unsigned char *all = malloc(10u * 262144u);
    assert(all);
    *size = 0;
    for (unsigned i = 0; i < 10; ++i) {
        int fd = __real_open(stores[i], O_RDONLY);
        if (fd < 0) continue;
        ssize_t n = __real_read(fd, all + *size, 262144);
        assert(n >= 0 && __real_close(fd) == 0);
        *size += (size_t)n;
    }
    return all;
}
/* An earlier core's bank at any level, across the bank's five slot files. */
static void write_bank_level(const char *const stores[10], int bank, uint32_t generation_number,
                             const unsigned char *raw, size_t raw_size, int level)
{
    mz_ulong packed = mz_compressBound(raw_size);
    unsigned char *data = malloc(24 + packed);
    assert(data && mz_compress2(data + 24, &packed, raw, raw_size, level) == MZ_OK && 24 + packed <= 5u * 262144u);
    memcpy(data, "HLPFS01", 8);
    put_le32(data + 8, generation_number);
    put_le32(data + 12, (uint32_t)packed);
    put_le32(data + 16, (uint32_t)raw_size);
    put_le32(data + 20, (uint32_t)mz_crc32(mz_crc32(0, data, 20), data + 24, packed));
    for (size_t slot = 0, at = 0; slot < 5; ++slot) {
        size_t part = 24 + packed - at < 262144 ? 24 + packed - at : 262144;
        int fd = __real_open(stores[bank * 5 + slot], O_RDWR | O_CREAT | O_TRUNC, 0600);
        assert(fd >= 0 && (!part || __real_write(fd, data + at, part) == (ssize_t)part) && __real_close(fd) == 0);
        at += part;
    }
    free(data);
}
static void expect_config(const char *text)
{
    char bytes[32] = {0};
    FILE *f = fopen("/valve/config.cfg", "r");
    assert(f && fread(bytes, 1, sizeof(bytes) - 1, f) == strlen(text) && !strcmp(bytes, text) && fclose(f) == 0);
}
/* The newest bank passes its CRC but cannot be imported (here: a relative
 * record name). Like a damaged bank, it must leave the older generation
 * restorable, and a later commit must outrank both banks: otherwise every
 * restart keeps selecting the unimportable bank and drops new saves. */
static void test_unimportable_bank(const char *archive, const char *const paths[10])
{
    char names[10][512]; const char *stores[10];
    for (unsigned i = 0; i < 10; i++) {
        assert(snprintf(names[i], sizeof(names[i]), "%s.restore", paths[i]) < (int)sizeof(names[i]));
        stores[i] = names[i];
    }
    unsigned char good[512], bad[512];
    write_bank(stores, 0, 5, good, snapshot_one(good, "/valve/config.cfg", "good\n"));
    write_bank(stores, 1, 6, bad, snapshot_one(bad, "valve/relative.cfg", "bad\n"));
    assert(!hlp_vfs_init(archive, NULL) && !hlp_vfs_restore(stores));
    expect_config("good\n");
    FILE *f = fopen("/valve/config.cfg", "w");
    assert(f && fputs("new\n", f) >= 0 && fclose(f) == 0);
    assert(!hlp_vfs_commit(stores));
    assert(!hlp_vfs_init(archive, NULL) && !hlp_vfs_restore(stores));
    expect_config("new\n");
    hlp_vfs_shutdown();
}

/* The last fatal error survives in the reserved end of the second bank,
 * is shown once, and never disturbs either checkpoint. A full bank written by
 * an earlier core owns that space: then nothing is stored or reported. */
static void test_fatal_record(const char *archive, const char *const paths[10])
{
    char names[10][512]; const char *stores[10]; char text[64];
    for (unsigned i = 0; i < 10; i++) {
        assert(snprintf(names[i], sizeof(names[i]), "%s.fatal", paths[i]) < (int)sizeof(names[i]));
        stores[i] = names[i]; unlink(names[i]);
    }
    assert(hlp_vfs_fatal_take(stores, text, sizeof text) == 0);
    unsigned char good[512], newer[512];
    write_bank(stores, 0, 5, good, snapshot_one(good, "/valve/config.cfg", "good\n"));
    write_bank(stores, 1, 6, newer, snapshot_one(newer, "/valve/config.cfg", "newer\n"));
    assert(hlp_vfs_fatal_store(stores, "out of memory | frame=7") == 0);
    assert(!hlp_vfs_init(archive, NULL) && !hlp_vfs_restore(stores));
    expect_config("newer\n");
    hlp_vfs_shutdown();
    memset(text, 0, sizeof text);
    assert(hlp_vfs_fatal_take(stores, text, 10) == 1 && !strcmp(text, "out of me"));
    assert(hlp_vfs_fatal_take(stores, text, sizeof text) == 0);
    assert(!hlp_vfs_init(archive, NULL) && !hlp_vfs_restore(stores));
    expect_config("newer\n");
    hlp_vfs_shutdown();
    /* Forge a bank-1 header that claims the whole bank (an older core's). */
    unsigned char header[24] = "HLPFS01";
    put_le32(header + 8, 7); put_le32(header + 12, 5u * 262144u - 24u);
    int fd = __real_open(stores[5], O_RDWR | O_CREAT, 0600);
    assert(fd >= 0 && __real_write(fd, header, sizeof header) == (ssize_t)sizeof header && __real_close(fd) == 0);
    assert(hlp_vfs_fatal_store(stores, "x") < 0 && errno == ENOSPC);
    assert(hlp_vfs_fatal_take(stores, text, sizeof text) == 0);
    for (unsigned i = 0; i < 10; i++) unlink(names[i]);
}

/* A checkpoint written over several frames: the same bank as one written at
 * once; until its last step a power cut returns the one before; a file changed
 * between two steps gives it up; a checkpoint at once completes it. */
static void bank_bytes(const char *const stores[10],int bank,unsigned char *out)
{
    memset(out,0,5*262144);
    for(int i=0;i<5;i++){int fd=__real_open(stores[bank*5+i],O_RDONLY);if(fd<0)continue;assert(__real_read(fd,out+i*262144,262144)>=0&&!__real_close(fd));}
}
static void test_sliced_checkpoint(const char *archive,const char *const paths[10])
{
    enum{FILES=8,CAP=100000};
    char names[10][512];const char *stores[10];store_names(names,stores,paths,"slices");
    static unsigned char block[CAP],bank[2][5*262144];
    static struct {unsigned char data[CAP];size_t size;int live;} copy[FILES],kept[FILES];
    char name[FILES][64];
    for(unsigned i=0;i<FILES;i++)snprintf(name[i],64,"valve/save/s%u.%s",i,i%4==3?"hl1":i%2?"bmp":"sav");
    for(int slices=0;slices<2;slices++){
        for(unsigned i=0;i<10;i++)unlink(names[i]);
        assert(!hlp_vfs_init(archive,NULL)&&!mkdir("valve/save",0700));
        for(unsigned i=0;i<3;i++){fill_level(block,90000,i+3);write_file(name[i],block,90000-i);}
        assert(!hlp_vfs_commit(stores));
        fill_random(block,90000,99);write_file(name[4],block,90000);write_file(name[1],block,0);assert(!unlink(name[2]));
        if(slices){
            assert(!hlp_vfs_commit_begin(stores));unsigned calls=0;int more;
            do{slices_left=1;size_t wrote=io_bytes[HLP_IO_WRITE],read=io_bytes[HLP_IO_READ];more=hlp_vfs_commit_tick(slice_expired);calls++;
               if(more)assert(io_bytes[HLP_IO_WRITE]-wrote<=16384&&io_bytes[HLP_IO_READ]-read<=8192);}while(more>0);
            assert(!more&&calls>10&&!hlp_vfs_checkpoint_pending());
        }else assert(!hlp_vfs_commit(stores));
        assert(!hlp_vfs_writable_bytes());
        bank_bytes(stores,1,bank[slices]);
    }
    assert(!memcmp(bank[0],bank[1],sizeof bank[0]));
    for(unsigned i=0;i<10;i++)unlink(names[i]);
    assert(!hlp_vfs_init(archive,NULL)&&!mkdir("valve/save",0700));
    uint32_t r=4711;unsigned published=0,given_up=0,cuts=0,completed=0,running=0,denied=0,open_reads=0;
    for(unsigned step=0;step<60000;step++){
        r=r*1664525u+1013904223u;unsigned i=(r>>8)%FILES,op=(r>>16)%100,n=(r>>4)%CAP;
        if(op<3){
            if(n%2)fill_random(block,n,r|1);else fill_level(block,n,r);
            write_file(name[i],block,n);memcpy(copy[i].data,block,n);copy[i].size=n;copy[i].live=1;
        }else if(op<5&&copy[i].live&&copy[i].size){
            /* Changed, and steps taken, while it is open for writing. */
            size_t at=(r>>7)%copy[i].size,part=1+(r>>12)%9000;if(part>CAP-at)part=CAP-at;
            fill_random(block,part,r|1);int fd=open(name[i],O_RDWR);assert(fd>=0&&lseek(fd,at,SEEK_SET)==(off_t)at&&write(fd,block,part)==(ssize_t)part);
            memcpy(copy[i].data+at,block,part);if(at+part>copy[i].size)copy[i].size=at+part;
            if(running&&i%4!=3){slices_left=3;assert(hlp_vfs_commit_tick(slice_expired)<0&&errno==EAGAIN);running=0;given_up++;}
            assert(!close(fd));
        }else if(op==5&&(r>>21)%3==0&&copy[i].live){assert(!unlink(name[i]));copy[i].live=0;}
        else if(op==6&&(r>>21)%3==0&&copy[i].live){
            unsigned j=(r>>20)%FILES;if(j==i)continue;
            assert(!rename(name[i],name[j]));copy[j]=copy[i];copy[i].live=0;
        }else if(op<12&&copy[i].live)expect_file(name[i],copy[i].data,copy[i].size);
        else if(op<16&&copy[i].live&&copy[i].size>2000&&running){
            /* A reader that stays open across steps, also over the last one. */
            int fd=open(name[i],O_RDONLY);assert(fd>=0);size_t at=0,part=copy[i].size/7+1;
            while(at<copy[i].size){
                ssize_t got=read(fd,block,part);assert(got>0&&!memcmp(block,copy[i].data+at,got));at+=got;
                if(running){slices_left=1+(r>>9)%8;int more=hlp_vfs_commit_tick(slice_expired);
                    if(more<0){assert(errno==EAGAIN);running=0;given_up++;} /* changed by an earlier step */
                    if(!more){running=0;published++;memcpy(kept,copy,sizeof kept);}}
            }
            assert(!close(fd));open_reads++;
        }else if(op==16)hlp_vfs_discard_checkpoint_cache();
        else if(op==17&&(r>>21)%2==0){int was=running;assert(!hlp_vfs_commit(stores));completed+=was;running=0;memcpy(kept,copy,sizeof kept);}
        else if(op==18&&(r>>21)%4==0){
            assert(!hlp_vfs_init(archive,NULL)&&!hlp_vfs_restore(stores));cuts+=running;running=0;
            struct stat st;if(stat("valve/save",&st))assert(!mkdir("valve/save",0700));
            for(unsigned k=0;k<FILES;k++){
                copy[k].live=k%4!=3&&kept[k].live;
                if(copy[k].live){copy[k]=kept[k];expect_file(name[k],copy[k].data,copy[k].size);}else assert(stat(name[k],&st)<0);
            }
        }else if(op<24&&!running&&hlp_vfs_checkpoint_pending()){
            if(op==23)checkpoint_alloc_budget=(r>>13)%4;
            if(!hlp_vfs_commit_begin(stores))running=1;else{assert(op==23&&errno==ENOMEM);denied++;}
            checkpoint_alloc_budget=-1;
        }else if(running){
            slices_left=1+(r>>9)%12;int more=hlp_vfs_commit_tick(slice_expired);
            if(more<0){assert(errno==EAGAIN);given_up++;running=0;}
            else if(!more){published++;running=0;memcpy(kept,copy,sizeof kept);assert(!hlp_vfs_checkpoint_pending());}
        }
    }
    for(unsigned i=0;i<FILES;i++)if(copy[i].live)expect_file(name[i],copy[i].data,copy[i].size);
    assert(published>200&&given_up>200&&cuts>20&&completed>30&&denied>10&&open_reads>200);
    /* A background read first: no save memory access while it runs. */
    dma.fd=__real_open(archive,O_RDONLY);assert(dma.fd>=0);dma.reject=dma.fail=0;
    static unsigned char staging[4*65536];hlp_vfs_set_prefetch_io(staging,sizeof staging,dma_start,dma_poll);
    write_file(name[0],block,50000);assert(!hlp_vfs_commit_begin(stores));
    int fd=open("valve/pak0.pak",O_RDONLY);assert(fd>=0);dma.delay=1000000;hlp_vfs_prefetch_fd(fd,70000,10000);assert(dma.active);
    size_t wrote=io_bytes[HLP_IO_WRITE];
    for(unsigned k=0;k<39;k++){slices_left=1;assert(hlp_vfs_commit_tick(slice_expired)==1&&dma.active&&io_bytes[HLP_IO_WRITE]==wrote);}
    dma.delay=0;int more;do{slices_left=4;hlp_vfs_prefetch_tick();more=hlp_vfs_commit_tick(slice_expired);}while(more>0);
    assert(!more&&io_bytes[HLP_IO_WRITE]>wrote&&!close(fd));
    hlp_vfs_shutdown();hlp_vfs_set_prefetch_io(NULL,0,NULL,NULL);assert(!__real_close(dma.fd));
    for(unsigned i=0;i<10;i++)unlink(names[i]);
    printf("Checkpoint in steps: same bank as at once; %u published, %u given up, %u completed at once, %u power cuts, %u readers across steps passed\n",
        published,given_up,completed,cuts,open_reads);
}

int main(int argc, char **argv)
{
    assert(argc == 12);
    hlp_vfs_set_storage_allocator(test_checkpoint_alloc,test_checkpoint_free);
    hlp_vfs_set_io_observer(observe_io);
    assert(hlp_vfs_init(argv[1], NULL) == 0);
    struct stat st;
    assert(stat("/", &st) == 0 && S_ISDIR(st.st_mode));
    assert(stat("valve/pak0.pak", &st) == 0 && S_ISREG(st.st_mode));
    int pack = open("VaLvE//./pAk0.PAK", O_RDONLY);
    char bytes[32] = {0};
    assert(pack >= 0 && read(pack, bytes, 4) == 4 && !memcmp(bytes, "PACK", 4));
    int copy = dup(pack);
    assert(copy >= 0 && lseek(copy, 0, SEEK_CUR) == 4);
    assert(lseek(copy, 0, SEEK_SET) == 0 && lseek(pack, 0, SEEK_CUR) == 0);
    assert(close(pack) == 0 && read(copy, bytes, 4) == 4 && close(copy) == 0);
    assert(open("valve/pak0.pak", O_WRONLY) < 0 && errno == EROFS);
    test_archive_cache(argv[1]);
    test_prefetch(argv[1]);
    test_prefetch_queue(argv[1]);
    test_async_warming(argv[1]);
    test_save_prefetch(argv[1],(const char *const *)(argv+2));
    assert(chdir("valve") == 0 && mkdir("save", 0755) == 0);
    assert(stat("save/../../valve/gameinfo.txt", &st) == 0);
    assert(stat("../../valve/gameinfo.txt", &st) < 0 && errno == EACCES);
    FILE *f = fopen("save/first.sav", "w+b");
    assert(f && fwrite("abc", 1, 3, f) == 3 && fflush(f) == 0);
    assert(fseek(f, 8, SEEK_SET) == 0 && fwrite("z", 1, 1, f) == 1 && fclose(f) == 0);
    int fd = open("save/first.sav", O_RDWR);
    assert(fd >= 0 && read(fd, bytes, 9) == 9 && !memcmp(bytes, "abc\0\0\0\0\0z", 9));
    assert(lseek(fd, -10, SEEK_CUR) < 0 && errno == EINVAL);
    assert(rename("save/first.sav", "save/current.sav") == 0);
    assert(stat("save/first.sav", &st) < 0 && stat("save/current.sav", &st) == 0 && st.st_size == 9);
    assert(unlink("save/current.sav") == 0 && stat("save/current.sav", &st) < 0);
    assert(lseek(fd, 0, SEEK_SET) == 0 && read(fd, bytes, 3) == 3 && !memcmp(bytes, "abc", 3));
    assert(close(fd) == 0);
    f = fopen("config.cfg", "w");
    assert(f && fputs("volume 0.5\n", f) >= 0 && fclose(f) == 0);
    f = fopen("config.cfg", "a+");
    assert(f && fseek(f, 0, SEEK_SET) == 0 && fputs("skill 1\n", f) >= 0 && fclose(f) == 0);
    f = fopen("config.cfg", "r");
    memset(bytes, 0, sizeof(bytes));
    assert(f && fread(bytes, 1, 19, f) == 19 && !strcmp(bytes, "volume 0.5\nskill 1\n") && fclose(f) == 0);
    DIR *dir = opendir(".");
    assert(dir);
    unsigned files = 0, dirs = 0;
    struct dirent *ent;
    while ((ent = readdir(dir))) { files += ent->d_type == DT_REG; dirs += ent->d_type == DT_DIR; }
    assert(files == 5 && dirs == 1 && closedir(dir) == 0);
    assert(chdir("save/..") == 0);
    char *cwd = getcwd(NULL, 0);
    assert(cwd && !strcmp(cwd, "/valve")); free(cwd);
    assert(open("absent/file", O_CREAT | O_RDWR, 0644) < 0 && errno == ENOENT);
    fd = open("huge", O_CREAT | O_RDWR, 0644);
    assert(fd >= 0 && lseek(fd, 4 * 1024 * 1024, SEEK_SET) >= 0);
    assert(write(fd, "x", 1) < 0 && errno == ENOSPC && close(fd) == 0);
    const char *const *stores = (const char *const *)(argv + 2);
    assert(hlp_vfs_commit(stores) < 0 && errno == ENOSPC);
    assert(unlink("huge") == 0);
    /* Incompressible data forces checkpoint I/O across the 256 KiB boundary. */
    unsigned char *large = malloc(400000);
    assert(large);
    unsigned state = 71;
    for (unsigned i = 0; i < 400000; ++i) {
        state ^= state << 13; state ^= state >> 17; state ^= state << 5;
        large[i] = (unsigned char)state;
    }
    fd = open("save/large.sav", O_CREAT | O_WRONLY, 0644);
    /* Large saves must grow without any large contiguous allocation. */
    allocation_limit = 16 * 1024;
    assert(fd >= 0 && write(fd, large, 400000) == 400000 && close(fd) == 0);
    fd = open("save/large.sav", O_RDWR);
    assert(fd >= 0 && lseek(fd, 16340, SEEK_SET) == 16340 && read(fd, bytes, 32) == 32 &&
           !memcmp(bytes, large + 16340, 32));
    memset(bytes, 0x6b, sizeof(bytes));
    assert(lseek(fd, 16340, SEEK_SET) == 16340 && write(fd, bytes, 32) == 32 &&
           lseek(fd, 16340, SEEK_SET) == 16340 && read(fd, bytes, 32) == 32);
    for (unsigned i = 0; i < sizeof(bytes); ++i) assert(bytes[i] == 0x6b);
    assert(lseek(fd, 16340, SEEK_SET) == 16340 && write(fd, large + 16340, 32) == 32 && close(fd) == 0);
    fd = open("save/paged.tmp", O_CREAT | O_RDWR, 0644);
    assert(fd >= 0 && write(fd, "abc", 3) == 3 && lseek(fd, 50000, SEEK_SET) == 50000 && write(fd, "z", 1) == 1 &&
           lseek(fd, 16340, SEEK_SET) == 16340 && read(fd, bytes, 32) == 32);
    for (unsigned i = 0; i < sizeof(bytes); ++i) assert(bytes[i] == 0);
    assert(lseek(fd, 49984, SEEK_SET) == 49984 && read(fd, bytes, 17) == 17 && bytes[16] == 'z');
    for (unsigned i = 0; i < 16; ++i) assert(bytes[i] == 0);
    int trunc = open("save/paged.tmp", O_WRONLY | O_TRUNC);
    assert(trunc >= 0 && write(trunc, "new", 3) == 3 && close(trunc) == 0 &&
           lseek(fd, 0, SEEK_SET) == 0 && read(fd, bytes, 3) == 3 && !memcmp(bytes, "new", 3));
    allocation_limit = 0;
    assert(lseek(fd, 20000, SEEK_SET) == 20000 && write(fd, "x", 1) < 0 && errno == ENOMEM);
    assert(hlp_vfs_commit(stores) < 0 && errno == ENOMEM);
    assert(lseek(fd, 0, SEEK_SET) == 0 && read(fd, bytes, 3) == 3 && !memcmp(bytes, "new", 3));
    allocation_limit = 16 * 1024;
    assert(close(fd) == 0 && unlink("save/paged.tmp") == 0);
    assert(hlp_vfs_checkpoint_pending());
    /* Commit must not duplicate a large raw snapshot or reserve the bank's
     * entire output capacity. The streaming compressor fits this bound. */
    allocation_limit = 384 * 1024;
    assert(hlp_vfs_commit(stores) == 0);
    assert(!hlp_vfs_checkpoint_pending());
    assert(io_calls[0] && io_calls[1] && io_bytes[0] && io_bytes[1] && !io_depth);
    size_t first_write_bytes = io_bytes[1];
    unsigned first_write_calls = io_calls[1];
    size_t original_size;unsigned char *original_snapshot=snapshot(stores,&original_size);
    /* With almost no allocations left (no read buffer, no index), the commit
     * still writes the same snapshot with bounded bulk SD writes. */
    for (int budget = 1; budget <= 3; budget += 2) {
        checkpoint_alloc_budget = budget;
        io_calls[1] = 0; io_bytes[1] = 0;
        assert(hlp_vfs_commit(stores) == 0);
        size_t actual_size;unsigned char *actual=snapshot(stores,&actual_size);
        assert(actual_size==original_size&&!memcmp(actual,original_snapshot,actual_size));free(actual);
        assert(io_bytes[1]<=first_write_bytes+4096&&io_calls[1]<=first_write_calls+2);
        checkpoint_alloc_budget = -1;
    }
    free(original_snapshot);
    f = fopen("config.cfg", "w");
    assert(f && fputs("generation two\n", f) >= 0 && fclose(f) == 0);
    assert(hlp_vfs_commit(stores) == 0);
    assert(hlp_vfs_restore(stores) < 0 && errno == EBUSY);
    fd = open("save/over-capacity.sav", O_CREAT | O_WRONLY, 0644);
    assert(fd >= 0 && write(fd, large, 400000) == 400000 && write(fd, large, 400000) == 400000 &&
           write(fd, large, 200000) == 200000 && close(fd) == 0);
    assert(hlp_vfs_commit(stores) < 0 && errno == ENOSPC);
    allocation_limit = SIZE_MAX;
    assert(hlp_vfs_init(argv[1], NULL) == 0 && hlp_vfs_restore(stores) == 0);
    fd = open("/valve/save/large.sav", O_RDONLY);
    assert(fd >= 0 && lseek(fd, 262140, SEEK_SET) == 262140 && read(fd, bytes, 32) == 32 &&
           !memcmp(bytes, large + 262140, 32) && close(fd) == 0);
    fd = open("/valve/save/large.sav", O_RDONLY);
    assert(fd >= 0);
    for (size_t at = 0; at < 400000; at += sizeof bytes) {
        size_t n = 400000 - at < sizeof bytes ? 400000 - at : sizeof bytes;
        assert(read(fd, bytes, n) == (ssize_t)n && !memcmp(bytes, large + at, n));
    }
    assert(close(fd) == 0);
    free(large);
    f = fopen("valve/config.cfg", "r");
    memset(bytes, 0, sizeof(bytes));
    assert(f && fread(bytes, 1, 15, f) == 15 && !strcmp(bytes, "generation two\n") && fclose(f) == 0);
    /* Damage the newest bank. Restore must select the older intact generation. */
    fd = __real_open(stores[5], O_WRONLY);
    assert(fd >= 0 && __real_lseek(fd, 24, SEEK_SET) == 24 && __real_write(fd, "broken", 6) == 6 && __real_close(fd) == 0);
    assert(hlp_vfs_init(argv[1], NULL) == 0 && hlp_vfs_restore(stores) == 0);
    f = fopen("valve/config.cfg", "r");
    memset(bytes, 0, sizeof(bytes));
    assert(f && fread(bytes, 1, 19, f) == 19 && !strcmp(bytes, "volume 0.5\nskill 1\n") && fclose(f) == 0);
    /* A synthetic noisy thumbnail-like stream fits the denser level 3 earlier
     * cores fell back to, but exceeds the bank at the fast level (no licensed
     * game data). During play that checkpoint fails at once: nothing is
     * re-encoded densely (only the new file is packed, once) and neither bank
     * changes. A bank written by an earlier core in that state stays saveable:
     * its one-time migration at boot re-packs densely, restores the complete
     * bytes and records the level, so later checkpoints copy the record. */
    assert(unlink("valve/save/large.sav") == 0);
    const size_t fallback_size = 2200000;
    unsigned char *fallback = malloc(fallback_size);
    assert(fallback);
    state = 197;
    for (size_t i = 0; i < fallback_size; ++i) {
        state ^= state << 13; state ^= state >> 17; state ^= state << 5;
        fallback[i] = (i & 8) ? 0 : (unsigned char)state;
    }
    mz_ulong bound = mz_compressBound(fallback_size), fast_size = bound, dense_size = bound;
    unsigned char *compressed = malloc(bound);
    assert(compressed && mz_compress2(compressed, &fast_size, fallback, fallback_size, 1) == MZ_OK);
    assert(mz_compress2(compressed, &dense_size, fallback, fallback_size, 3) == MZ_OK);
    assert(fast_size > 5u * 262144u && dense_size < 5u * 262144u - 4096u);
    free(compressed);
    fd = open("valve/save/fallback.sav", O_CREAT | O_WRONLY, 0600);
    assert(fd >= 0 && write(fd, fallback, fallback_size) == (ssize_t)fallback_size && close(fd) == 0);
    size_t kept_size; unsigned char *kept = slot_bytes(stores, &kept_size);
    uint64_t play_before, play_reused, play_after; size_t play_retained;
    hlp_vfs_checkpoint_counters(&play_before, &play_reused, &play_retained);
    assert(hlp_vfs_commit(stores) < 0 && errno == ENOSPC && hlp_vfs_checkpoint_pending());
    hlp_vfs_checkpoint_counters(&play_after, &play_reused, &play_retained);
    assert(play_after - play_before == fallback_size);
    size_t same_size; unsigned char *same = slot_bytes(stores, &same_size);
    assert(same_size == kept_size && !memcmp(same, kept, kept_size)); free(same); free(kept);
    unsigned char *old_raw = malloc(4 + 260 + fallback_size);
    assert(old_raw);
    memset(old_raw, 0, 4 + 260); put_le32(old_raw, 1);
    strcpy((char *)old_raw + 4, "/valve/save/fallback.sav");
    put_le32(old_raw + 4 + 256, (uint32_t)fallback_size);
    memcpy(old_raw + 4 + 260, fallback, fallback_size);
    for (unsigned i = 5; i < 10; ++i) unlink(stores[i]);
    write_bank_level(stores, 0, 900, old_raw, 4 + 260 + fallback_size, 3);
    free(old_raw);
    assert(hlp_vfs_init(argv[1], NULL) == 0 && hlp_vfs_restore(stores) == 0 && hlp_vfs_checkpoint_pending());
    assert(hlp_vfs_commit(stores) == 0);
    assert(hlp_vfs_init(argv[1], NULL) == 0 && hlp_vfs_restore(stores) == 0 && !hlp_vfs_checkpoint_pending());
    fd = open("valve/save/fallback.sav", O_RDONLY);
    assert(fd >= 0);
    for (size_t at = 0; at < fallback_size; at += sizeof bytes) {
        size_t n = fallback_size - at < sizeof bytes ? fallback_size - at : sizeof bytes;
        assert(read(fd, bytes, n) == (ssize_t)n && !memcmp(bytes, fallback + at, n));
    }
    assert(close(fd) == 0);
    /* The dense re-pack is recorded in the index: the next checkpoint after
     * a restart copies it instead of re-encoding the 2.2 MB file again. */
    uint64_t dense_before, dense_reused, dense_after; size_t dense_retained;
    hlp_vfs_checkpoint_counters(&dense_before, &dense_reused, &dense_retained);
    assert(hlp_vfs_commit(stores) == 0);
    hlp_vfs_checkpoint_counters(&dense_after, &dense_reused, &dense_retained);
    assert(dense_after == dense_before);
    free(fallback);
    test_full_bank(argv[1],(const char *const *)(argv+2));
    test_late_packing(argv[1],(const char *const *)(argv+2));
    test_sliced_checkpoint(argv[1],(const char *const *)(argv+2));
    test_incremental_cache(argv[1],stores);
    test_long_session(argv[1],stores);
    test_cap_pressure(argv[1],stores);
    test_interrupted_header(argv[1],stores);
    test_old_format_bank(argv[1],stores);
    test_unimportable_bank(argv[1],stores);
    test_fatal_record(argv[1],stores);
    hlp_vfs_shutdown();
    assert(checkpoint_allocations>0&&checkpoint_allocations==checkpoint_releases);
    hlp_vfs_set_storage_allocator(NULL,NULL);
    hlp_vfs_set_io_observer(NULL);
    puts("Pocket filesystem tests passed: streamed PACK, POSIX operations, bounds, compressed checkpoints, bank-only persistent files, damaged-bank recovery and the fatal record");
    return 0;
}
