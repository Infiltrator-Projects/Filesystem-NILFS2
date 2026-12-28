/* SPDX-License-Identifier: GPL-3.0-or-later */
static int writable(const Volume *v)
{
    if((v->h->capabilities&IFS_FS_HOST_READ_ONLY)||!v->state)return IFS_FS_ACCESS;
    return (v->dirty||v->plan)?IFS_FS_BUSY:0;
}
static int lookup(const State *s,const char *path,unsigned *len)
{
    if(!path||*path!='/')return -2;
    unsigned n=0;while(n<=NAME_LIMIT&&path[n+1])n++;
    if(!legal(path+1,n))return -2;
    *len=n;
    for(unsigned j=0;j<FILES;j++)if(s->file[j].len==n&&
        equal((const uint8_t *)s->file[j].name,(const uint8_t *)path+1,n))return (int)j;
    return -1;
}
static State *clone_state(const Volume *v)
{
    State *s=reserve(v,sizeof(*s));if(s)copy_bytes(s,v->state,sizeof(*s));
    return s;
}
static int submit(Volume *v,State *s)
{
    for(unsigned i=0;i<FILES;i++){
        File *f=s->file+i;
        clear_bytes(f->name+f->len,sizeof(f->name)-f->len);
        clear_bytes(f->run+f->count,(RUNS-f->count)*sizeof(Run));
    }
    int rc=commit_state(v,s);
    if(!rc)copy_bytes(v->state,s,sizeof(*s));
    release(v,s);return rc;
}
static int recover_impl(Volume *v,uint32_t flags,uint64_t *count)
{
    if(!count||flags)return IFS_FS_INVALID;
    *count=0;
    if(!v->state||(v->h->capabilities&IFS_FS_HOST_READ_ONLY))return IFS_FS_ACCESS;
    if(v->plan||v->dirty==2)return IFS_FS_BUSY;
    if(!v->dirty)return drain(v);
    IfsFsVolumeInfoV2 vi={.structure_bytes=sizeof(vi)};
    void *raw=NULL;int rc=load_volume(v->h,&raw,&vi);if(rc)return rc;
    Volume *fresh=raw;
    State *s=reserve(v,sizeof(*s));
    rc=s?inspect(fresh,s):IFS_FS_NO_MEMORY;
    if(!rc&&(fresh->dirty!=1||!equal((const uint8_t*)s,v->state,sizeof(*s))))rc=IFS_FS_CORRUPT;
    if(!rc)rc=write_copy(v,s,1);
    release(v,s);destroy(fresh);if(rc)return rc;
    v->dirty=0;
    uint64_t errors=0;rc=check_impl(v,0,&errors);
    if(!rc)*count=1;
    return rc;
}
static int change_entry(Volume *v,const char *src,const char *dest,uint32_t type)
{
    int rc=writable(v);if(rc)return rc;
    rc=drain(v);if(rc)return rc;
    if(type!=IFS_FS_ENTRY_FILE)return IFS_FS_UNSUPPORTED;
    const State *s=v->state;unsigned n=0;
    int i=lookup(s,src,&n);if(i==-2)return IFS_FS_INVALID;
    if(dest){
        if(i<0)return IFS_FS_NOT_FOUND;
        int other=lookup(s,dest,&n);
        if(other==-2)return IFS_FS_INVALID;
        if(other>=0&&other!=i)return IFS_FS_EXISTS;
        if(other==i)return 0;
    }else{
        if(i>=0)return IFS_FS_EXISTS;
        for(i=0;i<FILES&&s->file[i].len;i++){}
        if(i==FILES)return IFS_FS_NO_SPACE;
    }
    State *next=clone_state(v);if(!next)return IFS_FS_NO_MEMORY;
    File *f=next->file+i;
    if(!dest)f->stamp=now(v);
    f->len=n;copy_bytes(f->name,(dest?dest:src)+1,n+1);
    return submit(v,next);
}
static int remove_impl(Volume *v,const char *path)
{
    int rc=writable(v);if(rc)return rc;
    rc=drain(v);if(rc)return rc;
    unsigned n=0;int i=lookup(v->state,path,&n);
    if(i<0)return i==-2?IFS_FS_INVALID:IFS_FS_NOT_FOUND;
    State *s=clone_state(v);if(!s)return IFS_FS_NO_MEMORY;
    clear_bytes(s->file+i,sizeof(File));return submit(v,s);
}
/* Each partial data segment has one finfo and a pair of 64-bit
 * values per block. Records must not straddle summary pages. */
static unsigned sum_bytes(unsigned n){return (n>250?96:88)+16*n;}
static unsigned prefix(unsigned n){return blocks(sum_bytes(n));}
typedef struct {unsigned file,start,count,gap,size,move;} Move;
typedef struct {uintptr_t id;unsigned done,n;Move move[FILES];} Plan;
static int vacant(const State *s,const Plan *q,unsigned b,unsigned n)
{
    if(b<3*s->per||b>usable_end(s)||n>usable_end(s)-b)return 0;
    if(!n)return 1;
    for(unsigned j=b/s->per;j<=(b+n-1)/s->per;j++)
        if(s->used[j]&&b<j*s->per+s->used[j])return 0;
    if(q)for(unsigned j=0;j<q->n;j++){
        const Move *x=q->move+j;
        unsigned a=x->start-(x->move?prefix(x->count):0);
        if(b<x->start+x->count+x->gap&&a<b+n)return 0;
    }
    return 1;
}
static unsigned choose(const State *s,const Plan *q,unsigned n,unsigned gap)
{
    unsigned h=prefix(n);
    for(unsigned j=3;j<s->segs-7;j++){
        /* Cleaning can reset a source segment's append position while
         * executing an earlier move. Reserve independent clean segments
         * for planned moves. Ordinary writes can still append to a tail. */
        if(q&&s->used[j])continue;
        unsigned a=j*s->per+s->used[j];
        if(s->used[j]+h+n<=s->per&&vacant(s,q,a,h+n+gap))return a+h;
    }
    return 0;
}
static int subrange(const File *f,File *next,unsigned start,unsigned end)
{
    unsigned at=0;
    for(unsigned j=0;j<f->count&&at<end;j++){
        unsigned stop=at+f->run[j].n,a=at>start?at:start,b=stop<end?stop:end;
        if(a<b){int rc=add_run(next,f->run[j].at+a-at,b-a);if(rc)return rc;}
        at=stop;
    }
    return at<end?IFS_FS_CORRUPT:0;
}
static int replace(Volume *v,unsigned i,uint64_t at,const uint8_t *src,
                   unsigned n,unsigned dest,unsigned size)
{
    const State *before=v->state;const File *old=before->file+i;
    unsigned total=blocks(size);
    unsigned first=dest?0:(unsigned)((at>old->size?old->size:at)/B);
    unsigned end=dest?total:blocks((unsigned)(at+n));
    if(size<old->size)first=end=total;
    if(end>total||first>end)return IFS_FS_INVALID;
    unsigned count=end-first;
    State *s=clone_state(v);if(!s)return IFS_FS_NO_MEMORY;
    File *f=s->file+i;f->size=size;f->count=0;
    if(!dest)f->stamp=now(v);
    int rc=subrange(old,f,0,first);
    /* Write independent data summaries into unused segment tails. Only
     * one checkpoint publishes the complete list of new physical runs.
     * Until that succeeds no live block in the old view can be reused. */
    unsigned remaining=count,logical_start=first;
    while(!rc&&remaining){
        unsigned count=remaining,start=dest?dest:choose(s,NULL,count,0);
        if(!start&&!dest){
            unsigned low=0,high=remaining;
            while(low<high){
                unsigned mid=low+(high-low+1)/2;
                if(choose(s,NULL,mid,0))low=mid;else high=mid-1;
            }
            if(low){count=low;start=choose(s,NULL,count,0);}
        }
        unsigned h=prefix(count);
        if(!start||start<h||!vacant(s,NULL,start-h,count+h)||
           start%s->per+count>s->per||start%s->per!=s->used[start/s->per]+h){
            rc=IFS_FS_NO_SPACE;break;
        }
        rc=add_run(f,start,count);if(rc)break;
        uint8_t page[B],*sum=NULL;
        uint32_t crc=0;
        if(!rc&&count){
            sum=reserve(v,h*B);if(!sum){release(v,s);return IFS_FS_NO_MEMORY;}
            clear_bytes(sum,h*B);
            p64(sum+64,i+11);p64(sum+72,s->cno+1);p32(sum+80,count);p32(sum+84,count);
            for(unsigned j=0;j<count;j++){
                uint8_t *p=sum+(j>=250?96:88)+16*j;
                p64(p,start+j);p64(p+8,logical_start+j);
            }
            log_start(sum,s,11,h+count,1,sum_bytes(count),s->cno+1,(uint64_t)s->cno*2+1);
            crc=crc32(s->seed,sum+4,h*B-4);
        }
        for(unsigned j=0;!rc&&j<count;j++){
            unsigned logical=logical_start+j,lo=logical*B,hi=lo+B;
            if(lo<old->size&&(lo<at||hi>at+n)){
                unsigned b=ptr_at(old,logical);
                if(!b){rc=IFS_FS_CORRUPT;break;}
                rc=disk_block(v,b,page);if(rc)break;
                if(hi>old->size)clear_bytes(page+(old->size-lo),hi-old->size);
            }else clear_bytes(page,B);
            if(n&&lo<at+n&&hi>at){
                uint64_t a=lo>at?lo:at,z=hi<at+n?hi:at+n;
                copy_bytes(page+(a-lo),src+(a-at),(unsigned)(z-a));
            }
            crc=crc32(crc,page,B);rc=page_io(v,start+j,page,0);
        }
        if(!rc&&count){
            p32(sum,crc);
            for(unsigned j=0;j<h&&!rc;j++)rc=page_io(v,start-h+j,sum+j*B,0);
            s->used[start/s->per]=start%s->per+count;
        }
        release(v,sum);
        logical_start+=count;remaining-=count;
    }
    if(!rc&&total>end)rc=subrange(old,f,end,total);
    if(rc){release(v,s);return rc;}
    return submit(v,s);
}
enum { BATCH=2u<<20 };
static int drain(Volume *v)
{
    if(!v->buffered)return 0;
    if(v->dirty)return IFS_FS_BUSY;
    const State *s=v->state;
    unsigned at=s->file[v->file_id].size;
    int rc=replace(v,v->file_id,at,v->cache,v->buffered,0,at+v->buffered);
    if(!rc||v->dirty)v->buffered=0;
    return rc;
}
static int change_data(Volume *v,const char *path,uint64_t at,const void *src,unsigned n,int resize)
{
    int rc=writable(v);if(rc)return rc;
    if(!src&&n)return IFS_FS_INVALID;
    if(at>MAX_DATA*B||n>MAX_DATA*B-at)return IFS_FS_NO_SPACE;
    State *s=v->state;unsigned len;
    int i=lookup(s,path,&len);
    if(i<0)return i==-2?IFS_FS_INVALID:IFS_FS_NOT_FOUND;
    File *f=s->file+i;
    if(v->buffered&&(resize||v->file_id!=(unsigned)i||at!=f->size+v->buffered||
                    n>BATCH-v->buffered||n%B)){
        rc=drain(v);if(rc)return rc;
    }
    if((!resize&&!n)||(resize&&at==f->size))return 0;
    if(!resize&&at==f->size+v->buffered&&!(at%B)&&!(n%B)&&n<=BATCH){
        if(!v->cache)v->cache=reserve(v,BATCH);
        if(!v->cache)return IFS_FS_NO_MEMORY;
        copy_bytes(v->cache+v->buffered,src,n);v->buffered+=n;v->file_id=(unsigned)i;
        return 0;
    }
    unsigned size=resize||at+n>f->size?(unsigned)(at+n):f->size;
    return replace(v,(unsigned)i,at,src,n,0,size);
}
static int sync_impl(Volume *v)
{
    if(v->h->capabilities&IFS_FS_HOST_READ_ONLY)return IFS_FS_ACCESS;
    int rc=drain(v);if(rc)return rc;
    return v->dirty?IFS_FS_BUSY:barrier(v);
}
SESSION_CALL(create_file,(void*h,const char*p,uint32_t type),change_entry(v,p,NULL,type))
SESSION_CALL(rename_file,(void*h,const char*a,const char*b),b?change_entry(v,a,b,IFS_FS_ENTRY_FILE):IFS_FS_INVALID)
SESSION_CALL(remove_file,(void*h,const char*p),remove_impl(v,p))
SESSION_CALL(write_file,(void*h,const char*p,uint64_t a,const void*d,uint32_t n),change_data(v,p,a,d,n,0))
SESSION_CALL(truncate_file,(void*h,const char*p,uint64_t n),change_data(v,p,n,NULL,0,1))
SESSION_CALL(recover_volume,(void*h,uint32_t f,uint64_t*n),recover_impl(v,f,n))
SESSION_CALL(sync_volume,(void*h),sync_impl(v))
static const IfsFsVolumeOpsV2 volume_ops={
    .header={2,sizeof(volume_ops),IFS_FS_GROUP_VOLUME,0,IFS_FS_VOLUME_QUERY|IFS_FS_VOLUME_FORMAT|
        IFS_FS_VOLUME_CHECK|IFS_FS_VOLUME_REPAIR|IFS_FS_VOLUME_SYNC},
    .query=mounted_query,.format=format_volume,.check=check_volume,.repair=recover_volume,.sync=sync_volume};
