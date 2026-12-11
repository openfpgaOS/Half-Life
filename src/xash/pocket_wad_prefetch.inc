/* SPDX-License-Identifier: GPL-3.0-or-later */
int HLP_PrefetchWadLump(searchpath_t *sp,int index,int mode)
{
    const wfile_t *wad=sp->wad;
    if(!wad||index<0||index>=wad->numlumps)return -1;
    const dlumpinfo_t *lump=&wad->lumps[index];
    if(lump->attribs&ATTR_COMPRESSED)return -1; /* compressed lumps cannot be hinted as raw data */
    file_t *file=wad->handle;
    if(!file||file->ztk||file->flags||file->offset<0||lump->filepos<0||lump->disksize<=0||
       lump->filepos>file->real_length||lump->disksize>file->real_length-lump->filepos)return -1;
    uint64_t at=(uint64_t)file->offset+(uint64_t)lump->filepos;
    if(at>UINT32_MAX||(uint64_t)lump->disksize>UINT32_MAX-at)return -1;
    extern void hlp_vfs_prefetch_fd(int,uint32_t,uint32_t);
    extern void hlp_vfs_warm_fd(int,uint32_t,uint32_t);
    extern void hlp_vfs_warm_common_fd(int,uint32_t,uint32_t);
    extern int hlp_vfs_ready_fd(int,uint32_t,uint32_t);
    if(mode==3)return hlp_vfs_ready_fd(file->handle,(uint32_t)at,lump->disksize);
    if(mode==2)hlp_vfs_warm_common_fd(file->handle,(uint32_t)at,lump->disksize);
    else if(mode)hlp_vfs_warm_fd(file->handle,(uint32_t)at,lump->disksize);
    else hlp_vfs_prefetch_fd(file->handle,(uint32_t)at,lump->disksize);
    return 0;
}
