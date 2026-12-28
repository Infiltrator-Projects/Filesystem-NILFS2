/* SPDX-License-Identifier: GPL-3.0-or-later */
static int dat_records(Volume *v,const State *s,Image *m)
{
    uint8_t *desc=NULL;
    int rc=dat_page(v,m,0,&desc);if(rc)return rc;
    allocator(desc);m->nvirtual=m->count;
    for(unsigned j=0;j<=m->nvirtual;j++){
        rc=claim(v,m,j,j,s->cno);if(rc)return rc;
    }
    for(unsigned i=0;i<FILES;i++){
        const File *f=s->file+i;
        for(unsigned j=0;j<f->count;j++){
            Run r=f->run[j];
            for(unsigned b=r.at;b<r.at+r.n;b++){
                rc=claim(v,m,b,b,s->cno);if(rc)return rc;
            }
        }
    }
    unsigned n=0;
    for(unsigned key=0;key<MAX_DAT;key++)if(m->dat[key]){
        unsigned id;
        rc=append_page(v,m,3,key,0,m->dat[key],&id);if(rc)return rc;
        m->dat[key]=NULL;m->list[n++]=(Pair){key,id};
    }
    inode_record(m->sr+16,0100000,0,s->created,n);
    return build_tree(v,m,3,m->sr+16,m->list,NULL,n);
}
static uint8_t *summary_field(Image *m,unsigned n)
{
    if(m->bytes%B+n>B)m->bytes+=B-m->bytes%B;
    if(m->bytes>MAX_SUM*B-n)return NULL;
    unsigned at=m->bytes;m->bytes+=n;return m->sum+at;
}
static void log_start(uint8_t *p,const State *s,unsigned flags,unsigned n,unsigned records,
                      unsigned bytes,unsigned cno,uint64_t seq)
{
    p32(p+8,0x1eaffa11);p16(p+12,64);p16(p+14,flags);p64(p+16,seq);
    p64(p+24,s->created);p64(p+32,2*s->per);p32(p+40,n);p32(p+44,records);
    p32(p+48,bytes);p64(p+56,cno);
    p32(p+4,crc32(s->seed,p+8,bytes-8));
}
static int summary(const State *s,Image *m)
{
    m->bytes=64;
    for(unsigned j=0;j<m->count;){
        unsigned id=m->page[j].ino,end=j,ndata=0;
        while(end<m->count&&m->page[end].ino==id){ndata+=!m->page[end].level;end++;}
        uint8_t *p=summary_field(m,24);if(!p)return IFS_FS_NO_SPACE;
        p64(p,id);p64(p+8,s->cno);p32(p+16,end-j);p32(p+20,ndata);m->files++;
        while(j<end){
            const Page *a=m->page+j;
            unsigned bytes=(id==3)==(a->level!=0)?16:8;
            p=summary_field(m,bytes);if(!p)return IFS_FS_NO_SPACE;
            p64(p,id==3?a->key:j+1);
            if(bytes==16)p64(p+8,id==3?a->level:a->key);
            j++;
        }
    }
    m->sumblocks=blocks(m->bytes);m->base=anchor_at(s)+m->sumblocks;
    m->n=m->sumblocks+m->count+1;
    if(m->n>=s->per||m->n>4096)return IFS_FS_NO_SPACE;
    log_start(m->sum,s,7,m->n,m->files,m->bytes,s->cno,(uint64_t)s->cno*2);
    return 0;
}
static int prepare(Volume *v,State *s,Image *m)
{
    clear_bytes(m,sizeof(*m));
    p16(m->sr+4,400);p64(m->sr+8,s->created);
    int rc=files(v,s,m);if(!rc)rc=dat_records(v,s,m);
    if(!rc)rc=summary(s,m);
    if(rc)return rc;
    unsigned active=anchor_at(s)/s->per;
    s->used[0]=s->used[1]=s->used[2]=0;
    s->used[active]=m->n;s->clean=s->segs-2;
    for(unsigned j=3;j<s->segs;j++)if(s->used[j])s->clean--;
    if(s->clean<8)return IFS_FS_NO_SPACE;
    for(unsigned j=0;j<m->count;j++){
        Page a=m->page[j];uint8_t *p=a.data;
        if(a.ino==4&&a.key==s->cno/21&&!a.level)
            p64(p+(s->cno%21)*192+40,m->n);
        if(a.ino==5){
            p64(p,s->clean);p64(p+8,s->segs-s->clean);p64(p+16,s->segs-1);
            for(unsigned k=0;k<s->segs;k++)if(s->used[k]||k==2){
                uint8_t *d=p+32+k*16;
                p64(d,s->created);p32(d+8,s->used[k]);p32(d+12,2);
            }
        }
        if(a.ino==3){
            if(a.level)physical_pointers(p,0,m->base);
            else if(a.key>=2&&a.key<=2+m->nvirtual/128){
                for(unsigned k=0;k<128;k++){
                    unsigned id=(a.key-2)*128+k;
                    if(id&&id<=m->nvirtual)p64(p+k*32,m->base+id-1);
                }
            }
        }
    }
    physical_pointers(m->sr+16+56,1,m->base);
    p32(m->sr,crc32(s->seed,m->sr+4,396));
    uint32_t c=crc32(s->seed,m->sum+4,m->sumblocks*B-4);
    for(unsigned i=0;i<m->count;i++)c=crc32(c,m->page[i].data,B);
    p32(m->sum,crc32(c,m->sr,B));
    return 0;
}
static int metadata_io(Volume *v,const State *s,Image *m,int verify)
{
    int rc=0;
    for(unsigned j=0;!rc&&j<m->sumblocks;j++)rc=page_io(v,anchor_at(s)+j,m->sum+j*B,verify);
    for(unsigned j=0;!rc&&j<m->count;j++)rc=page_io(v,m->base+j,m->page[j].data,verify);
    if(!rc)rc=page_io(v,m->base+m->count,m->sr,verify);
    return rc;
}
static int write_copy(Volume *v,State *s,unsigned back)
{
    int rc=header_io(v,s,back,0);
    return rc?rc:barrier(v);
}
static int format_impl(const IfsFsHostRuntimeV2 *h,uint32_t variant,const char *label,uint32_t flags)
{
    if(!ifs_fs_host_v2_valid(h))return IFS_FS_INVALID;
    if(h->capabilities&IFS_FS_HOST_READ_ONLY)return IFS_FS_ACCESS;
    if(variant!=2||flags)return IFS_FS_UNSUPPORTED;
    Volume v={.h=h};State *s=reserve(&v,sizeof(*s));if(!s)return IFS_FS_NO_MEMORY;
    int rc=geometry(&v,s);
    if(!rc&&label)for(unsigned i=0;label[i];i++){
        if(i>=79||label[i]<32||label[i]>126){rc=IFS_FS_INVALID;break;}
        s->label[i]=(uint8_t)label[i];
    }
    if(!rc)rc=ifs_fs_host_random_bytes_v2(h,s->uuid,16);
    Image *m=NULL;
    if(!rc){
        s->uuid[6]=(s->uuid[6]&15u)|64u;s->uuid[8]=(s->uuid[8]&63u)|128u;
        s->seed=le32(s->uuid);s->created=now(&v);s->cno=1;
        m=reserve(&v,sizeof(*m));rc=m?prepare(&v,s,m):IFS_FS_NO_MEMORY;
    }
    uint8_t zero[B];clear_bytes(zero,B);
    if(!rc)rc=page_io(&v,0,zero,0);
    if(!rc)rc=page_io(&v,s->total-1,zero,0);
    if(!rc)rc=barrier(&v);
    if(!rc)rc=metadata_io(&v,s,m,0);
    if(!rc)rc=page_io(&v,s->per,zero,0);
    if(!rc)rc=page_io(&v,2*s->per,zero,0);
    if(!rc)rc=barrier(&v);
    if(!rc)rc=write_copy(&v,s,0);
    if(!rc)rc=write_copy(&v,s,1);
    if(!rc){uint32_t found=0;rc=probe(h,&found);}
    if(m)free_image(&v,m);
    release(&v,s);return rc;
}
static int profile(IfsFsFormatProfileV2 *p)
{
    if(!p||p->structure_bytes<sizeof(*p))return IFS_FS_INVALID;
    *p=(IfsFsFormatProfileV2){.structure_bytes=sizeof(*p),
        .flags=IFS_FS_FORMAT_ACCEPTS_LABEL|IFS_FS_FORMAT_REQUIRE_CHECK,
        .format_variant=2,.probe_variant=2,.exact_block_bytes=B,
        .layout=IFS_FS_LAYOUT_MULTI_EXTENT,.minimum_bytes=256u<<20,
        .recommended_bytes=512u<<20,.maximum_bytes=UINT64_C(2)<<30};
    return 0;
}
static const IfsFsFormatProfileOpsV2 format_ops={
    .header={2,sizeof(format_ops),IFS_FS_GROUP_FORMAT_PROFILE,0,IFS_FS_FORMAT_PROFILE_DEFAULT},
    .get_default=profile};
