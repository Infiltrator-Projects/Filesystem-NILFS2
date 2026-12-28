static atomic_flag opening=ATOMIC_FLAG_INIT;
static int conflict(int writer)
{
    int busy=0;
    ifs_fs_session_lock_v2(&sessions.guard);
    for(IfsFsSessionLinkV2 *l=sessions.head;l;l=l->next){
        Volume *v=l->volume;
        if(writer||!(v->h->capabilities&IFS_FS_HOST_READ_ONLY)){busy=1;break;}
    }
    ifs_fs_session_unlock_v2(&sessions.guard);
    return busy;
}
static int mount_volume(const IfsFsHostRuntimeV2 *h,void **out,IfsFsVolumeInfoV2 *info)
{
    if(!out||!info||info->structure_bytes<sizeof(*info)||!ifs_fs_host_v2_valid(h))
        return IFS_FS_INVALID;
    *out=NULL;
    if(atomic_flag_test_and_set(&opening))return IFS_FS_BUSY;
    int writer=!(h->capabilities&IFS_FS_HOST_READ_ONLY);
    void *raw=NULL;
    int rc=conflict(writer)?IFS_FS_BUSY:load_volume(h,&raw,info);
    Volume *v=raw;
    if(!rc&&(writer||(v->segments<=MAX_SEG&&v->first==1))){
        uint8_t sb[176];rc=read_bytes(h,1024,sb,sizeof(sb));
        if(!rc&&le32(sb+12)!=le32(sb+152)){
            if(writer)rc=IFS_FS_UNSUPPORTED;
        }else if(!rc){
        v->state=reserve(v,sizeof(State));
        if(!v->state)rc=IFS_FS_NO_MEMORY;
        else{
            rc=inspect(v,v->state);
            /* load_volume already walked and validated the selected
             * checkpoint. Kernel segments may use a different placement
             * from the offline allocator. Keep that reader in this case. */
            if(rc==IFS_FS_UNSUPPORTED&&!writer&&!v->dirty){
                release(v,v->state);v->state=NULL;rc=IFS_FS_OK;
            }
        }
    }
    }
    if(!rc&&v->state){info->max_name_bytes=NAME_LIMIT;info->total_bytes=h->volume_bytes;info->free_bytes=v->free;}
    if(!rc)rc=ifs_fs_session_publish_v2(&sessions,&v->session,v,out);
    if(rc&&v)destroy(v);
    atomic_flag_clear(&opening);return rc;
}
static int format_volume(const IfsFsHostRuntimeV2 *h,uint32_t variant,const char *label,uint32_t flags)
{
    if(atomic_flag_test_and_set(&opening))return IFS_FS_BUSY;
    int rc=conflict(1)?IFS_FS_BUSY:format_impl(h,variant,label,flags);
    atomic_flag_clear(&opening);return rc;
}
static int check_impl(Volume *v,uint32_t flags,uint64_t *errors)
{
    if(!errors||flags)return IFS_FS_INVALID;
    *errors=0;
    if(!v->state)return IFS_FS_UNSUPPORTED;
    int flush_rc=drain(v);if(flush_rc)return flush_rc;
    IfsFsVolumeInfoV2 info={.structure_bytes=sizeof(info)};
    void *raw=NULL;int rc=load_volume(v->h,&raw,&info);
    if(!rc){
        Volume *fresh=raw;State *s=reserve(v,sizeof(*s));
        if(!s)rc=IFS_FS_NO_MEMORY;
        else if(fresh->cno!=v->cno)rc=IFS_FS_CORRUPT;
        else {rc=inspect(fresh,s);if(!rc&&(fresh->dirty||!equal((const uint8_t*)s,v->state,sizeof(*s))))rc=IFS_FS_CORRUPT;}
        release(v,s);destroy(fresh);
    }
    if(rc==IFS_FS_CORRUPT)*errors=1;
    return rc;
}
#define SESSION_CALL(name,args,call) static int name args{ \
    void *raw; int rc=ifs_fs_session_lookup_v2(&sessions,h,0,&raw); \
    if(rc)return rc; \
    Volume *v=raw;rc=(call);ifs_fs_session_return_v2(&sessions,&v->session);return rc;}
SESSION_CALL(check_volume,(void*h,uint32_t flags,uint64_t*n),check_impl(v,flags,n))
