/* SPDX-License-Identifier: GPL-3.0-or-later
 * Resolve the winning search path without opening/registering an asset.
 * mode: 0 staging, 1 transient CPU copy, 2 bounded common first-use copy,
 * 3 nonblocking readiness (1 ready, 0 unfinished, -1 unsupported). */
static int HLP_PrefetchRange(file_t *handle,fs_offset_t offset,fs_offset_t length,int mode)
{
    if(!handle||handle->ztk||handle->flags||offset<0||length<=0||
       offset>handle->real_length||length>handle->real_length-offset||handle->offset<0)return -1;
    uint64_t at=(uint64_t)handle->offset+(uint64_t)offset;
    if(at>UINT32_MAX||(uint64_t)length>UINT32_MAX-at)return -1;
    extern void hlp_vfs_prefetch_fd(int,uint32_t,uint32_t);
    extern void hlp_vfs_warm_fd(int,uint32_t,uint32_t);
    extern void hlp_vfs_warm_common_fd(int,uint32_t,uint32_t);
    extern int hlp_vfs_ready_fd(int,uint32_t,uint32_t);
    if(mode==3)return hlp_vfs_ready_fd(handle->handle,(uint32_t)at,(uint32_t)length);
    if(mode==2)hlp_vfs_warm_common_fd(handle->handle,(uint32_t)at,(uint32_t)length);
    else if(mode)hlp_vfs_warm_fd(handle->handle,(uint32_t)at,(uint32_t)length);
    else hlp_vfs_prefetch_fd(handle->handle,(uint32_t)at,(uint32_t)length);
    return 0;
}
int HLP_PrefetchAsset(const char *name,int mode)
{
    int index;char fixed[MAX_SYSPATH];
    if(!name||FS_CheckNastyPath(name))return -1;
    searchpath_t *sp=FS_FindFile(name,&index,fixed,sizeof fixed,0);
    if(!sp)return -1;
    if(sp->type==SEARCHPATH_WAD){
        extern int HLP_PrefetchWadLump(searchpath_t *,int,int);
        return HLP_PrefetchWadLump(sp,index,mode);
    }else if(sp->type==SEARCHPATH_PAK&&sp->pack&&index>=0&&index<sp->pack->numfiles){
        dpackfile_t *file=&sp->pack->files[index];
        return HLP_PrefetchRange(sp->pack->handle,file->filepos,file->filelen,mode);
    }
    /* Loose files and compressed entries retain their normal demand path;
     * never fall through to a lower-priority PACK with different contents. */
    return -1;
}
