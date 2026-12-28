/* SPDX-License-Identifier: GPL-3.0-or-later
 * Decode the live namespace, then regenerate every native metadata tree
 * from it to check ownership, ordering, lengths, usage and generations.
 * A different allocation policy is not an invitation to rewrite a disk.
 */
static int drain(Volume *v);
static IfsFsSessionRegistryV2 sessions=IFS_FS_SESSION_REGISTRY_INIT_V2;
static uint64_t now(const Volume *v)
{
    uint64_t n=v->h->realtime_ns?v->h->realtime_ns(v->h->context):0;
    return n>=v->state->timebase?n-v->state->timebase:0;
}
static int add_run(File *f,unsigned start,unsigned n)
{
    if(!n)return 0;
    if(f->count){
        Run *r=&f->run[f->count-1];
        if(r->at+r->n==start){r->n+=n;return 0;}
    }
    if(f->count==RUNS)return IFS_FS_NO_SPACE;
    f->run[f->count++]=(Run){start,n};return 0;
}
static unsigned ptr_at(const File *f,unsigned logical)
{
    for(unsigned i=0;i<f->count;i++){
        Run r=f->run[i];
        if(logical<r.n)return r.at+logical;
        logical-=r.n;
    }
    return 0;
}
static int disk_block(const Volume *v,const File *f,unsigned logical,uint8_t *p)
{
    unsigned b=ptr_at(f,logical);
    if(!b||b>=v->state->end)return IFS_FS_CORRUPT;
    return read_bytes(v->h,(uint64_t)b*B,p,B);
}
static int integer(const uint8_t **cursor,const uint8_t *end,uint64_t *value)
{
    const uint8_t *p=*cursor;
    if(p>=end)return IFS_FS_CORRUPT;
    unsigned n=1;
    while(n<=8&&(p[0]&(1u<<(n-1))))n++;
    if((unsigned)(end-p)<n)return IFS_FS_CORRUPT;
    if(n==9)*value=le64(p+1);
    else{
        uint64_t a=0;
        for(unsigned i=0;i<n;i++)a|=(uint64_t)p[i]<<(8*i);
        *value=a>>n;
    }
    *cursor=p+n;return 0;
}
static int file_key(State *s,unsigned tree,const uint8_t *k,unsigned bytes)
{
    if(bytes<48||k[1]!=1||le32(k+20)!=UINT32_MAX)return IFS_FS_UNSUPPORTED;
    uint64_t ino=le64(k+32),offset=le64(k+24),target=tree==0?ino:tree==1?offset:le64(k+40);
    if(tree==1&&target==ROOT_INO)return 0;
    if(target<=ROOT_INO||target>ROOT_INO+FILES)return IFS_FS_UNSUPPORTED;
    File *f=&s->file[target-ROOT_INO-1];
    if(tree==1){
        if(ino||k[2]!=29||bytes<96||le64(k+72)>(uint64_t)s->end*B||f->generation)return IFS_FS_CORRUPT;
        const uint8_t *p=k+88;uint64_t gen=0;
        for(unsigned i=0;i<12;i++){
            int rc=integer(&p,k+bytes,&gen);if(rc)return rc;
            if(i==0)f->stamp=gen;
        }
        if(!gen||gen>UINT32_MAX)return IFS_FS_CORRUPT;
        f->generation=(unsigned)gen;f->size=(unsigned)le64(k+72);
        return 0;
    }
    if(!f->generation)return IFS_FS_CORRUPT;
    if(tree==2){
        if(ino!=ROOT_INO||k[2]!=10||bytes<56||k[48]!=8||f->len)return IFS_FS_CORRUPT;
        unsigned n=bytes-49;
        while(n&&!k[49+n-1])n--;
        if(!legal((const char *)k+49,n))return IFS_FS_CORRUPT;
        f->len=n;memcpy(f->name,k+49,n);
        return 0;
    }
    if(k[2]!=6||bytes!=48||!f->len)return IFS_FS_UNSUPPORTED;
    uint64_t pointer=le64(k+40);unsigned size=le32(k+16);
    if((pointer&127)!=1||pointer>>48||size%8||!size||size>SECTORS||
       offset>blocks(f->size)*8)return IFS_FS_CORRUPT;
    unsigned b=(unsigned)(pointer>>7);
    if((pointer>>7)>=s->end||b<FIRST||size/8>UNIT-b%UNIT)return IFS_FS_CORRUPT;
    return add_run(f,b,size/8);
}
static int read_files(Volume *v,State *s,Metadata *m)
{
    static const unsigned order[]={1,2,0};
    for(unsigned j=0;j<3;j++){
        unsigned tree=order[j];uint8_t *p=m->node;
        uint64_t off=(uint64_t)root_bucket(s,tree)*NODE;
        int rc=read_bytes(v->h,off,p,B);if(rc)return rc;
        if(le64(p+16)!=(le64(s->uuid)^UINT64_C(0x90135c78b99e07f5))||
           le64(p+136)!=node_seq(s,tree))return IFS_FS_UNSUPPORTED;
        unsigned n=160+8*le16(p+158);
        if(n>NODE)return IFS_FS_CORRUPT;
        if(n>B){rc=read_bytes(v->h,off+B,p+B,n-B);if(rc)return rc;}
        if(le64(p)!=checksum(1,p+16,n-16))return IFS_FS_CORRUPT;
        for(unsigned at=160;at<n;){
            unsigned bytes=p[at]*8;
            if(!bytes||bytes>n-at)return IFS_FS_CORRUPT;
            rc=file_key(s,tree,p+at,bytes);if(rc)return rc;
            at+=bytes;
        }
    }
    for(unsigned i=0;i<FILES;i++)if(!!s->file[i].len!=!!s->file[i].generation)return IFS_FS_CORRUPT;
    return 0;
}
static int decode(Volume *v,State *s,unsigned *stale)
{
    memset(s,0,sizeof(*s));*stale=0;
    s->end=(unsigned)(v->h->volume_bytes/B)-UNIT;
    uint8_t layout[512],p[B];
    int rc=read_bytes(v->h,3584,layout,512);if(rc)return rc;
    rc=layout_valid(layout,v->h->volume_bytes/512);if(rc)return rc;
    if(layout[17]!=9||layout[18]!=3)return IFS_FS_UNSUPPORTED;
    uint64_t seq[3]={0};
    for(unsigned i=0;i<3;i++){
        uint64_t at=sb_at(s,i);
        if(le64(layout+24+i*8)!=at)return IFS_FS_UNSUPPORTED;
        rc=read_bytes(v->h,at*512,p,B);if(rc)return rc;
        if(!has_magic(p+24))continue;
        unsigned n=le32(p+124);
        if(n>(B-FIXED)/8)return IFS_FS_UNSUPPORTED;
        if(le64(p)!=checksum(1,p+16,FIXED-16+n*8)||le64(p+8))continue;
        if(!equal(p+240,layout,512)||le16(p+16)!=VERSION_BCH||
           le64(p+104)!=at||!le64(p+112)||le64(p+112)>UINT32_MAX||
           le32(p+FIXED)!=17||le32(p+FIXED+4)!=11)return IFS_FS_UNSUPPORTED;
        if(s->txg&&(!equal(s->uuid,p+40,32)||!equal(s->uuid+32,p+FIXED+16,16)))return IFS_FS_CORRUPT;
        seq[i]=le64(p+112);
        if(s->txg<seq[i]){
            s->txg=seq[i];s->timebase=le64(p+128);
            memcpy(s->uuid,p+40,32);memcpy(s->uuid+32,p+FIXED+16,16);
            memcpy(s->label,p+72,32);
        }
    }
    if(!s->txg)return IFS_FS_CORRUPT;
    Metadata *m=reserve(v,sizeof(*m));if(!m)return IFS_FS_NO_MEMORY;
    rc=read_files(v,s,m);
    if(!rc)rc=account(s,m);
    if(!rc)rc=roots(v,s,m,1);
    if(!rc)rc=log_record(v,s,m,1);
    for(unsigned i=0;!rc&&i<3;i++){
        if(seq[i]!=s->txg){
            if(seq[i]&&seq[i]+1!=s->txg)rc=IFS_FS_CORRUPT;
            *stale|=1u<<i;continue;
        }
        label_bytes(s,i,m,p);
        rc=page_io(v,sb_at(s,i)*512,p,B,1);
    }
    release(v,m);return rc;
}
static int check_impl(Volume *v,uint32_t flags,uint64_t *errors)
{
    if(!errors||flags)return IFS_FS_INVALID;
    *errors=0;
    if(v->native)return IFS_FS_UNSUPPORTED;
    int rc=drain(v);if(rc)return rc;
    State *s=reserve(v,sizeof(*s));if(!s)return IFS_FS_NO_MEMORY;
    unsigned stale=0;
    rc=decode(v,s,&stale);
    if(!rc&&(stale||!equal((const uint8_t*)s,(const uint8_t*)v->state,sizeof(*s))))rc=IFS_FS_CORRUPT;
    if(rc==IFS_FS_CORRUPT)*errors=1;
    release(v,s);return rc;
}
static int recover_impl(Volume *v,uint32_t flags,uint64_t *count)
{
    if(!count||flags)return IFS_FS_INVALID;
    *count=0;
    if(v->h->capabilities&IFS_FS_HOST_READ_ONLY)return IFS_FS_ACCESS;
    if(v->plan||v->dirty==2)return IFS_FS_BUSY;
    if(!v->dirty)return drain(v);
    State *s=reserve(v,sizeof(*s));if(!s)return IFS_FS_NO_MEMORY;
    unsigned stale=0;
    int rc=decode(v,s,&stale);
    if(!rc&&(stale!=v->stale||!equal((const uint8_t*)s,(const uint8_t*)v->state,sizeof(*s))))rc=IFS_FS_CORRUPT;
    Metadata *m=NULL;
    if(!rc){m=reserve(v,sizeof(*m));if(!m)rc=IFS_FS_NO_MEMORY;}
    if(!rc)rc=account(s,m);
    if(!rc)rc=roots(v,s,m,1);
    if(!rc)rc=log_record(v,s,m,1);
    if(!rc)rc=write_copies(v,s,m,stale);
    release(v,m);release(v,s);
    if(!rc){v->dirty=v->stale=0;uint64_t errors;rc=check_impl(v,0,&errors);}
    if(!rc)*count=1;
    return rc;
}
