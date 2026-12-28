/* SPDX-License-Identifier: GPL-3.0-or-later
 * Native NILFS2 log records. Field references: nilfs-utils 0dbc06d,
 * sbin/mkfs.c and linux/nilfs2_ondisk.h. No reserved-field extensions.
 */
enum { B=4096, FILES=(B-32)/16, NAME_LIMIT=255, RUNS=128,
       MAX_SEG=34, MAX_META=2040, MAX_DAT=4113, MAX_SUM=12, MAX_LIVE=98304,
       MAX_DATA=MAX_LIVE-1, LEAF_GROUPS=(MAX_DATA+254)/255 };
typedef struct {unsigned at,n;} Run;
typedef struct {
    char name[NAME_LIMIT+1];
    unsigned len,size,count,stamp;
    Run run[RUNS];
} File;
typedef struct {
    unsigned total,per,segs,end,created,cno,seed,clean,used[MAX_SEG];
    uint8_t uuid[16],label[80];
    File file[FILES];
} State;
typedef struct {unsigned key,ptr;} Pair;
typedef struct {unsigned ino,key,level;uint8_t *data;} Page;
typedef struct {
    uint8_t sr[B],sum[MAX_SUM*B],*dat[MAX_DAT];
    Page page[MAX_META];
    unsigned count,bytes,files,base,n,sumblocks,nvirtual,live,owners;
    Pair list[MAX_DAT],a[LEAF_GROUPS],b[LEAF_GROUPS];
} Image;
static void clear_bytes(void*d,unsigned n){uint8_t*p=d;while(n--)*p++=0;}
static int disk_block(const Volume*v,unsigned b,uint8_t*p)
{return read_bytes(v->h,(uint64_t)b*B,p,B);}
static void p16(uint8_t *p,unsigned x){p[0]=(uint8_t)x;p[1]=(uint8_t)(x>>8);}
static void p32(uint8_t *p,unsigned x){p16(p,x);p16(p+2,x>>16);}
static void p64(uint8_t *p,uint64_t x){p32(p,(unsigned)x);p32(p+4,(unsigned)(x>>32));}
static void *reserve(const Volume *v,size_t n){return v->h->allocate(v->h->context,n);}
static void release(const Volume *v,void *p){if(p)v->h->release(v->h->context,p);}
static unsigned now(const Volume *v)
{return v->h->realtime_ns?(unsigned)(v->h->realtime_ns(v->h->context)/1000000000u):0;}
static int barrier(const Volume *v){return v->h->flush(v->h->context)?IFS_FS_IO_ERROR:0;}
static int raw_write(const Volume *v,unsigned b,const uint8_t *page)
{
    if(v->h->cancelled&&v->h->cancelled(v->h->context))return IFS_FS_BUSY;
    return ifs_fs_host_write_bytes_v2(v->h,(uint64_t)b*B,page,B);
}
static int page_io(const Volume *v,unsigned block,const uint8_t *page,int verify)
{
    int rc=verify?0:raw_write(v,block,page);if(rc)return rc;
    uint8_t actual[B];rc=disk_block(v,block,actual);if(rc)return rc;
    if(!equal(actual,page,B))return verify?IFS_FS_CORRUPT:IFS_FS_IO_ERROR;
    return 0;
}
static unsigned blocks(unsigned size){return (size+B-1)/B;}

static unsigned anchor_at(const State *s){return (s->cno&1)?1:s->per;}
static int geometry(const Volume *v,State *s)
{
    uint64_t bytes=v->h->volume_bytes;
    if(bytes<(256u<<20)||bytes>(UINT64_C(2)<<30)||bytes%B||B%v->h->logical_sector_bytes)
        return IFS_FS_UNSUPPORTED;
    clear_bytes(s,sizeof(*s));s->total=(unsigned)(bytes/B);s->per=2048;
    while(s->per<16384&&(s->total-1)/s->per>=34)s->per*=2;
    s->segs=(s->total-1)/s->per;s->end=s->segs*s->per;
    return s->segs>=17&&s->segs<=MAX_SEG?0:IFS_FS_UNSUPPORTED;
}
static void superblock(const State *s,uint8_t *p)
{
    clear_bytes(p,1024);p32(p,2);p16(p+6,0x3434);p16(p+8,280);p32(p+12,s->seed);
    p32(p+20,2);p64(p+24,s->segs);p64(p+32,(uint64_t)s->total*B);p64(p+40,1);
    p32(p+48,s->per);p32(p+52,5);p64(p+56,s->cno);p64(p+64,anchor_at(s));
    p64(p+72,(uint64_t)s->cno*2);p64(p+80,s->clean*s->per);p64(p+88,s->created);
    p64(p+104,s->created);p16(p+114,50);p16(p+116,1);p16(p+118,1);
    p64(p+120,s->created);p32(p+128,15552000);p32(p+140,11);p16(p+144,128);
    p16(p+146,32);p16(p+148,192);p16(p+150,16);
    copy_bytes(p+152,s->uuid,16);copy_bytes(p+168,s->label,80);
    p32(p+16,crc32(s->seed,p,280));
}
static int header_io(const Volume *v,const State *s,unsigned back,int verify)
{
    uint8_t p[B];clear_bytes(p,B);superblock(s,p+(back?0:1024));
    return page_io(v,back?s->total-1:0,p,verify);
}
static int append_page(Volume *v,Image *m,unsigned id,unsigned key,unsigned level,
                       uint8_t *existing,unsigned *index)
{
    if(m->count>=MAX_META)return IFS_FS_NO_SPACE;
    uint8_t *p=existing?existing:reserve(v,B);if(!p)return IFS_FS_NO_MEMORY;
    if(!existing)clear_bytes(p,B);
    m->page[m->count]=(Page){id,key,level,p};*index=++m->count;return 0;
}
static uint8_t *data_page(Image *m,unsigned id){return m->page[id-1].data;}
static void free_image(Volume *v,Image *m)
{
    for(unsigned i=0;i<m->count;i++)release(v,m->page[i].data);
    for(unsigned i=0;i<MAX_DAT;i++)release(v,m->dat[i]);
    release(v,m);
}
static void inode_record(uint8_t *p,unsigned mode,unsigned size,unsigned stamp,unsigned n)
{
    p64(p,n);p64(p+8,size);p64(p+16,stamp);p64(p+24,stamp);
    p16(p+48,mode);p16(p+50,mode==0040755?2:1);
}
static void node(uint8_t *p,unsigned root,unsigned level,unsigned n)
{
    p[0]=(uint8_t)root;p[1]=(uint8_t)level;p16(p+2,n);
}
static void node_pair(uint8_t *p,unsigned root,unsigned i,Pair x)
{
    p+=root?8:16;p64(p+8*i,x.key);p64(p+8*((root?3:255)+i),x.ptr);
}
static Pair pair_at(const Pair *list,const File *f,unsigned j)
{
    if(!f)return list[j];
    unsigned k=j;
    for(unsigned i=0;i<f->count;i++){
        if(k<f->run[i].n)return (Pair){j,f->run[i].at+k};
        k-=f->run[i].n;
    }
    return (Pair){0,0};
}
/* Compact direct maps hold six pointers. External nodes have fixed
 * 255-entry arrays. Balance every level before writing its parent. */
static int build_tree(Volume *v,Image *m,unsigned id,uint8_t *inode_page,
                      const Pair *list,const File *f,unsigned n)
{
    if(!n)return 0;
    uint8_t *p=inode_page+56;
    if(n<=6&&pair_at(list,f,n-1).key<6){
        for(unsigned i=0;i<n;i++){
            Pair x=pair_at(list,f,i);p64(p+8+8*x.key,x.ptr);
        }
        return 0;
    }
    unsigned level=1,extra=0;
    while(n>3){
        Pair *out=level==1?m->a:m->b;
        unsigned groups=(n+254)/255,at=0;
        if(groups>LEAF_GROUPS||level>2)return IFS_FS_NO_SPACE;
        for(unsigned g=0;g<groups;g++){
            unsigned count=(n-at+groups-g-1)/(groups-g),idx;
            Pair first=pair_at(list,f,at);
            int rc=append_page(v,m,id,first.key,level,NULL,&idx);if(rc)return rc;
            uint8_t *d=data_page(m,idx);node(d,0,level,count);
            for(unsigned i=0;i<count;i++)node_pair(d,0,i,pair_at(list,f,at++));
            out[g]=(Pair){first.key,idx};extra++;
        }
        list=out;f=NULL;n=groups;level++;
    }
    node(p,1,level,n);
    for(unsigned i=0;i<n;i++)node_pair(p,1,i,pair_at(list,f,i));
    p64(inode_page,le64(inode_page)+extra);
    return 0;
}
static void physical_pointers(uint8_t *p,unsigned root,unsigned base)
{
    unsigned n=root&&!(p[0]&1u)?6:le16(p+2);
    unsigned offset=root?(p[0]&1u?32:8):16+255*8;
    for(unsigned i=0;i<n;i++){
        uint8_t *a=p+offset+8*i;
        if(le64(a))p64(a,base+le64(a)-1);
    }
}
static int dat_page(Volume *v,Image *m,unsigned key,uint8_t **out)
{
    if(key>=MAX_DAT)return IFS_FS_NO_SPACE;
    if(!m->dat[key]){
        m->dat[key]=reserve(v,B);if(!m->dat[key])return IFS_FS_NO_MEMORY;
        clear_bytes(m->dat[key],B);
    }
    *out=m->dat[key];return 0;
}
static int claim(Volume *v,Image *m,unsigned id,unsigned addr,unsigned start)
{
    unsigned g=id/32768,slot=id%32768,bitmap=1+g*257;
    uint8_t *bits,*data;
    int rc=dat_page(v,m,bitmap,&bits);if(rc)return rc;
    rc=dat_page(v,m,bitmap+1+slot/128,&data);if(rc)return rc;
    uint8_t *p=bits+slot/8;unsigned bit=1u<<(slot%8);
    if(*p&bit)return IFS_FS_CORRUPT;
    *p|=(uint8_t)bit;
    uint8_t *d=m->dat[0]+4*g;
    p32(d,le32(d)-1);
    if(id){data+=32*(slot%128);p64(data,addr);p64(data+8,start);p64(data+16,UINT64_MAX);}
    return 0;
}
static unsigned dirent(uint8_t *p,unsigned id,const char *name,unsigned n)
{
    unsigned length=(12+n+7)&~7u;
    p64(p,id);p16(p+8,length);p[10]=(uint8_t)n;p[11]=id==2?2:1;
    copy_bytes(p+12,(const uint8_t *)name,n);return length;
}
static void allocator(uint8_t *p)
{for(unsigned j=0;j<1024;j++)p32(p+4*j,32768);}
static int files(Volume *v,const State *s,Image *m)
{
    unsigned dir,ifile,cp,cur,su;
    int rc=append_page(v,m,2,0,0,NULL,&dir);if(rc)return rc;
    rc=append_page(v,m,6,0,0,NULL,&ifile);if(rc)return rc;
    /* Grow the inode file in 32-inode blocks. Keep the old three-page
     * representation when no inode beyond the first page is allocated. */
    unsigned pages=3,page;
    Pair index[3+(FILES+10)/32];
    for(unsigned i=0;i<FILES;i++)if(s->file[i].len)pages=3+(i+11)/32;
    index[0]=(Pair){0,ifile};
    for(unsigned i=1;i<pages;i++){
        rc=append_page(v,m,6,i,0,NULL,&page);if(rc)return rc;
        index[i]=(Pair){i,page};
    }
    rc=append_page(v,m,4,0,0,NULL,&cp);if(rc)return rc;
    unsigned pos=s->cno/21;
    cur=cp;
    if(pos){rc=append_page(v,m,4,pos,0,NULL,&cur);if(rc)return rc;}
    uint8_t *checkpoint=data_page(m,cur)+(s->cno%21)*192;
    p64(data_page(m,cp),1);
    for(unsigned j=1;j<21;j++)p32(data_page(m,cp)+j*192,2);
    if(pos)for(unsigned j=0;j<21;j++)p32(data_page(m,cur)+j*192,2);
    if(pos)p32(data_page(m,cur)+4,1);
    p32(checkpoint,0);p64(checkpoint+24,s->cno);p64(checkpoint+32,s->created);
    uint8_t *ino=checkpoint+64;inode_record(ino,0100000,0,s->created,pages);
    rc=build_tree(v,m,6,ino,index,NULL,pages);if(rc)return rc;
    Pair cpmap[2]={{0,cp},{pos,cur}};
    inode_record(m->sr+144,0100000,0,s->created,pos?2:1);
    rc=build_tree(v,m,4,m->sr+144,cpmap,NULL,pos?2:1);if(rc)return rc;
    rc=append_page(v,m,5,0,0,NULL,&su);if(rc)return rc;
    inode_record(m->sr+272,0100000,0,s->created,1);p64(m->sr+272+64,su);
    uint8_t *records=data_page(m,ifile+2),*bits=data_page(m,ifile+1);
    uint8_t *root=records+2*128;
    inode_record(root,0040755,B,s->created,1);p64(root+64,dir);
    allocator(data_page(m,ifile));bits[0]=255;bits[1]=7;
    uint8_t *d=data_page(m,dir);
    unsigned last=dirent(d,2,".",1),at=last+dirent(d+last,2,"..",2);
    m->owners=1;m->live=1;
    for(unsigned i=0;i<FILES;i++){
        const File *f=s->file+i;if(!f->len)continue;
        unsigned id=i+11,n=blocks(f->size);
        if(f->len>NAME_LIMIT||n>MAX_DATA||m->live+n>MAX_LIVE)return IFS_FS_NO_SPACE;
        unsigned seen=0;
        for(unsigned j=0;j<f->count;j++){
            Run r=f->run[j];
            if(!r.n||r.at<3*s->per||r.at>=s->end||r.n>s->end-r.at||r.n>n-seen||
               r.at%s->per+r.n>s->used[r.at/s->per])return IFS_FS_CORRUPT;
            seen+=r.n;
        }
        if(seen!=n)return IFS_FS_CORRUPT;
        if(((12+f->len+7)&~7u)>B-at)return IFS_FS_NO_SPACE;
        last=at;at+=dirent(d+at,id,f->name,f->len);
        bits[id/8]|=(uint8_t)(1u<<(id%8));
        ino=data_page(m,ifile+2+id/32)+(id%32)*128;inode_record(ino,0100644,f->size,f->stamp,n);
        rc=build_tree(v,m,id,ino,NULL,f,n);if(rc)return rc;
        m->owners++;m->live+=n;
    }
    p16(d+last+8,B-last);
    p32(data_page(m,ifile),32768-10-m->owners);
    p64(checkpoint+48,m->owners);p64(checkpoint+56,m->live+m->count-6);
    return 0;
}
