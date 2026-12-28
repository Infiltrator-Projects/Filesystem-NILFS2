/* SPDX-License-Identifier: GPL-3.0-or-later */
static int legal(const char *name,unsigned n)
{
    if(!n||n>NAME_LIMIT||(n==1&&name[0]=='.')||
       (n==2&&name[0]=='.'&&name[1]=='.'))return 0;
    for(unsigned i=0;i<n;i++)if(name[i]<32||name[i]>126||name[i]=='/')return 0;
    return 1;
}
static int add_run(File *f,unsigned b,unsigned n)
{
    if(!n)return 0;
    if(f->count){
        Run *last=f->run+f->count-1;
        if(last->at+last->n==b){last->n+=n;return 0;}
    }
    if(f->count>=RUNS)return IFS_FS_NO_SPACE;
    f->run[f->count++]=(Run){b,n};return 0;
}

static unsigned ptr_at(const File *f,unsigned k)
{
    for(unsigned j=0;j<f->count;j++){
        if(k<f->run[j].n)return f->run[j].at+k;
        k-=f->run[j].n;
    }
    return 0;
}

static const uint8_t *cached_page(const Volume *v,uint64_t b)
{
    const Image *m=v->image;
    if(b<m->base||b>=m->base+m->count)return NULL;
    return m->page[b-m->base].data;
}
static void cleanup(Volume *v)
{
    if(v->image)free_image(v,v->image);
    release(v,v->state);release(v,v->plan);release(v,v->cache);
}
/* Keep the inactive checkpoint and seven clean segments for NILFS2.
 * Header free blocks count clean segments. Common V2 instead counts
 * every appendable page, including partially occupied segment tails. */
static unsigned usable_end(const State *s){return (s->segs-7)*s->per;}
static void activate(Volume *v,State *s,Image *m)
{
    if(v->image)free_image(v,v->image);
    v->image=m;v->dirty=0;v->cno=s->cno;v->free=0;
    for(unsigned j=3;j<s->segs-7;j++)v->free+=(uint64_t)(s->per-s->used[j])*B;
    copy_bytes(v->dat,m->sr+16,128);copy_bytes(v->cp,m->sr+144,128);
    copy_bytes(v->su,m->sr+272,128);
    unsigned cp=s->cno/21;
    for(unsigned j=0;j<m->count;j++)if(m->page[j].ino==4&&!m->page[j].level&&m->page[j].key==cp)
        copy_bytes(v->ifile,m->page[j].data+(s->cno%21)*192+64,128);
    clear_bytes(v->live,(s->segs+7)/8);
    for(unsigned j=0;j<s->segs;j++)if(s->used[j]||j==2)
        v->live[j/8]|=(uint8_t)(1u<<(j%8));
}
/* Visit each external node once. The contiguous logical keys, all
 * physical DAT translations and every node byte are subsequently
 * checked by reconstruction before any session is published. */
static int collect(Volume *v,File *f,const uint8_t *p,unsigned root,
                   unsigned level,unsigned *total,unsigned *budget)
{
    unsigned cap=root?3:255,base=root?8:16,n=le16(p+2);
    if(p[0]!=root||p[1]!=level||!level||level>3||!n||n>cap)return IFS_FS_CORRUPT;
    for(unsigned j=0;j<n;j++){
        if(le64(p+base+j*8)!=*total)return IFS_FS_CORRUPT;
        uint64_t ptr=le64(p+base+(cap+j)*8);
        if(!ptr||ptr>=v->limit)return IFS_FS_CORRUPT;
        if(level==1){
            if(*total>=blocks(f->size))return IFS_FS_CORRUPT;
            int rc=add_run(f,(unsigned)ptr,1);if(rc)return rc;
            (*total)++;
        }else{
            if(!*budget)return IFS_FS_CORRUPT;
            (*budget)--;
            uint64_t addr;uint8_t page[B];
            int rc=translate(v,ptr,&addr);if(rc)return rc;
            rc=physical(v,addr,page);if(rc)return rc;
            rc=collect(v,f,page,0,level-1,total,budget);if(rc)return rc;
        }
    }
    return 0;
}
static int decode_state(Volume *v,State *s)
{
    int rc=geometry(v,s);if(rc)return rc;
    if(v->segments!=s->segs||v->per!=s->per||v->first!=1||!v->cno||v->cno>=UINT32_MAX)
        return IFS_FS_UNSUPPORTED;
    uint8_t a[B],b[B],root[128];rc=disk_block(v,0,a);if(rc)return rc;
    rc=disk_block(v,s->total-1,b);if(rc)return rc;
    const uint8_t *sb=a+1024;
    if(le64(sb+56)!=v->cno||le64(b+56)>v->cno||v->cno-le64(b+56)>1)return IFS_FS_UNSUPPORTED;
    s->created=le32(sb+88);s->seed=le32(sb+12);s->cno=(unsigned)v->cno;
    copy_bytes(s->uuid,sb+152,16);copy_bytes(s->label,sb+168,80);
    if(le32(s->uuid)!=s->seed||s->label[79]||le64(sb+64)!=anchor_at(s))return IFS_FS_UNSUPPORTED;
    v->dirty=le64(b+56)!=v->cno;
    if(v->dirty){
        if(le64(b+64)!=(s->cno%2?s->per:1)||le64(b+72)!=2*(v->cno-1))return IFS_FS_CORRUPT;
        rc=anchor(v->h,b);if(rc)return rc;
    }
    rc=meta(v,v->su,0,1,b);if(rc)return rc;
    for(unsigned j=0;j<s->segs;j++)s->used[j]=le32(b+32+j*16+8);
    for(unsigned j=s->segs-7;j<s->segs;j++)if(s->used[j])return IFS_FS_UNSUPPORTED;
    rc=inode(v,2,root);if(rc)return rc;
    for(unsigned k=0;k<=FILES;k++){
        Dirent d;rc=scan(v,root,NULL,0,k,&d);
        if(rc==IFS_FS_END)break;
        if(rc)return rc;
        if(k>=FILES||d.id<11||d.id>=11+FILES||d.type!=1||!legal(d.name,d.n))return IFS_FS_UNSUPPORTED;
        File *f=s->file+d.id-11;
        if(f->len)return IFS_FS_CORRUPT;
        for(unsigned i=0;i<FILES;i++)if(s->file[i].len==d.n&&
            equal((const uint8_t*)s->file[i].name,(const uint8_t*)d.name,d.n))return IFS_FS_CORRUPT;
        copy_bytes(f->name,d.name,d.n);f->len=d.n;
        uint8_t in[128];rc=inode(v,d.id,in);if(rc)return rc;
        if(le64(in+8)>(uint64_t)MAX_DATA*B)return IFS_FS_UNSUPPORTED;
        f->size=le32(in+8);f->stamp=le32(in+24);
        unsigned n=blocks(f->size),total=0,budget=LEAF_GROUPS+(LEAF_GROUPS+254)/255;
        if(in[56]){
            rc=collect(v,f,in+56,1,in[57],&total,&budget);if(rc)return rc;
        }else{
            if(n>6)return IFS_FS_CORRUPT;
            while(total<n){
                uint64_t addr=le64(in+64+8*total);
                if(addr>=s->end)return IFS_FS_CORRUPT;
                rc=add_run(f,(unsigned)addr,1);if(rc)return rc;
                total++;
            }
        }
        if(total!=n)return IFS_FS_CORRUPT;
    }
    return 0;
}
static int inspect(Volume *v,State *s)
{
    int rc=decode_state(v,s);if(rc)return rc;
    Image *m=reserve(v,sizeof(*m));if(!m)return IFS_FS_NO_MEMORY;
    rc=prepare(v,s,m);
    if(!rc)rc=metadata_io(v,s,m,1);
    if(!rc)rc=header_io(v,s,0,1);
    if(!rc&&!v->dirty)rc=header_io(v,s,1,1);
    if(rc)free_image(v,m);
    else{
        unsigned dirty=v->dirty;
        activate(v,s,m);v->dirty=dirty;
    }
    return rc;
}
static int commit_state(Volume *v,State *s)
{
    if(s->cno>=UINT32_MAX-1)return IFS_FS_NO_SPACE;
    s->cno++;
    unsigned used[MAX_SEG]={0};
    for(unsigned i=0;i<FILES;i++){
        const File *f=s->file+i;
        for(unsigned j=0;j<f->count;j++){
            unsigned g=f->run[j].at/s->per;
            if(g>=s->segs)return IFS_FS_CORRUPT;
            used[g]=1;
        }
    }
    for(unsigned j=3;j<s->segs;j++)if(!used[j])s->used[j]=0;
    Image *m=reserve(v,sizeof(*m));if(!m)return IFS_FS_NO_MEMORY;
    int rc=prepare(v,s,m);
    if(!rc){v->dirty=2;rc=barrier(v);}
    if(!rc)rc=metadata_io(v,s,m,0);
    if(!rc)rc=barrier(v);
    if(!rc)rc=write_copy(v,s,0);
    if(!rc)rc=write_copy(v,s,1);
    if(!rc)activate(v,s,m);
    else free_image(v,m);
    return rc;
}
