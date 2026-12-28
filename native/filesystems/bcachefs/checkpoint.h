/* SPDX-License-Identifier: GPL-3.0-or-later
 * Read a clean, single-device Linux checkpoint from its live leaf roots.
 * The offline writer still requires an exact, regenerable allocation map.
 * No journal replay, recovery, allocation or mutation is allowed here.
 */
typedef struct {
    unsigned at,end;
    Position pos;
    uint32_t size;
} SetCursor;
typedef struct {
    uint64_t ino[FILES];
    unsigned count,root;
    uint8_t kind[MAX_BUCKETS],generation[MAX_BUCKETS],metadata[MAX_BUCKETS];
    uint16_t used[MAX_BUCKETS],referenced[MAX_BUCKETS];
    uint8_t claimed[MAX_BUCKETS*UNIT/8];
    unsigned logical[FILES];
} NativeFiles;

static int inode_slot(const NativeFiles *files,uint64_t ino)
{
    unsigned lo=0,hi=files->count;
    while(lo<hi){
        unsigned mid=lo+(hi-lo)/2;
        if(files->ino[mid]<ino)lo=mid+1;
        else hi=mid;
    }
    return lo<files->count&&files->ino[lo]==ino?(int)lo:-1;
}
static int visible_key(State *s,NativeFiles *files,unsigned tree,
                       const uint8_t *format,const uint8_t *key,Position k,unsigned size)
{
    unsigned type=key[2],prefix=(key[1]&127)?5u:format[0];
    if(key[0]<prefix)return IFS_FS_CORRUPT;
    unsigned bytes=(key[0]-prefix)*8;
    const uint8_t *v=key+prefix*8;
    /* A tombstone shadows only the same exact position in an older set.
     * Partial extent overlaps are rejected by the logical coverage test. */
    if(!type)return bytes?IFS_FS_CORRUPT:0;
    if(tree==4){
        if(k.inode||k.snapshot||k.offset>=member_buckets(s)||type!=27||bytes<24)
            return IFS_FS_UNSUPPORTED;
        unsigned b=(unsigned)k.offset,used=le32(v+16);
        if(used>SECTORS)return IFS_FS_CORRUPT;
        files->kind[b]=v[14];files->generation[b]=v[13];files->used[b]=used;
        return 0;
    }
    if(k.snapshot!=UINT32_MAX)return IFS_FS_UNSUPPORTED;
    if(tree!=0&&size)return IFS_FS_CORRUPT;
    if(tree==1){
        if(k.inode||type!=29||bytes<48)return IFS_FS_UNSUPPORTED;
        unsigned mode=(unsigned)(le64(v+16)>>36)&0170000;
        if(k.offset==ROOT_INO){
            if(files->root||mode!=0040000)return IFS_FS_CORRUPT;
            files->root=1;return 0;
        }
        if(mode!=0100000||k.offset<ROOT_INO||files->count>=FILES||
           le64(v+32)>(uint64_t)s->end*B)return IFS_FS_UNSUPPORTED;
        unsigned i=files->count++;
        files->ino[i]=k.offset;
        s->file[i].size=(unsigned)le64(v+32);
        return 0;
    }
    if(tree==2){
        if(k.inode!=ROOT_INO||type!=10||bytes<16||v[8]!=8)return IFS_FS_UNSUPPORTED;
        int i=inode_slot(files,le64(v));if(i<0)return IFS_FS_CORRUPT;
        File *f=s->file+i;
        unsigned n=bytes-9;
        while(n&&!v[8+n])n--;
        if(f->len||!legal((const char *)v+9,n))return IFS_FS_UNSUPPORTED;
        for(unsigned j=0;j<n;j++)if(!v[9+j])return IFS_FS_CORRUPT;
        f->len=n;memcpy(f->name,v+9,n);
        /* Only the original root's unambiguous CRC32C positions. */
        if(hash_name(s,f)!=k.offset)return IFS_FS_UNSUPPORTED;
        return 0;
    }
    if(type!=6||bytes!=8||!size||size%8)return IFS_FS_UNSUPPORTED;
    int i=inode_slot(files,k.inode);if(i<0)return IFS_FS_CORRUPT;
    File *f=s->file+i;
    uint64_t ptr=le64(v),sector=(ptr>>4)&UINT64_C(0xfffffffffff);
    if((ptr&15)!=1||((ptr>>48)&255)||sector%8)return IFS_FS_UNSUPPORTED;
    if(size>SECTORS||size>SECTORS-sector%SECTORS||sector+size>(uint64_t)s->end*8||
       k.offset!=(uint64_t)files->logical[i]+size||k.offset>blocks(f->size)*8u)
        return IFS_FS_CORRUPT;
    unsigned bucket=(unsigned)(sector/SECTORS),block=(unsigned)(sector/8);
    if(bucket<2||files->metadata[bucket]||files->kind[bucket]!=4||
       (ptr>>56)!=files->generation[bucket]||
       files->referenced[bucket]+size>files->used[bucket])return IFS_FS_CORRUPT;
    for(unsigned b=block;b<block+size/8;b++){
        unsigned mask=1u<<(b%8);
        if(files->claimed[b/8]&mask)return IFS_FS_CORRUPT;
        files->claimed[b/8]|=(uint8_t)mask;
    }
    files->referenced[bucket]+=size;files->logical[i]+=size;
    return add_run(f,block,size/8);
}

/* Each bset was verified in root_node(). Merge sorted sets in position
 * order. For repeated positions, the last physical set supersedes prior
 * values. This keeps memory proportional to the number of sets. */
static int read_leaf(const Volume *v,State *s,const NativeIndex *idx,NativeFiles *files,unsigned tree)
{
    const uint8_t *p=idx->node[tree];
    unsigned n=idx->bytes[tree];
    if(!p||!n||n>NODE||n%B)return IFS_FS_UNSUPPORTED;
    SetCursor *cur=reserve(v,(n/B)*sizeof(*cur));
    if(!cur)return IFS_FS_NO_MEMORY;
    unsigned count=0;int rc=0;
    for(unsigned at=0;at<n;){
        unsigned off=at+(at?16u:136u);
        unsigned end=off+24+le16(p+off+22)*8;
        if(end>n||count>=n/B){rc=IFS_FS_CORRUPT;goto done;}
        SetCursor *c=cur+count++;
        c->at=off+24;c->end=end;
        if(c->at<end){
            rc=key_position(p+80,p+c->at,p[c->at],&c->pos,&c->size);
            if(rc)goto done;
        }
        at=(end+B-1)/B*B;
    }
    for(;;){
        int best=-1;
        for(unsigned j=0;j<count;j++)if(cur[j].at<cur[j].end&&
           (best<0||compare(cur[j].pos,cur[best].pos)<=0))best=(int)j;
        if(best<0)break;
        Position pos=cur[best].pos;
        rc=visible_key(s,files,tree,p+80,p+cur[best].at,pos,cur[best].size);
        if(rc)break;
        for(unsigned j=0;j<count;j++){
            SetCursor *c=cur+j;
            if(c->at==c->end||compare(pos,c->pos))continue;
            c->at+=p[c->at]*8u;
            if(c->at<c->end){
                rc=key_position(p+80,p+c->at,p[c->at],&c->pos,&c->size);
                if(rc)goto done;
            }
        }
    }
done:
    release(v,cur);return rc;
}

static int native_state(Volume *v,State *s)
{
    if(!(v->h->capabilities&IFS_FS_HOST_READ_ONLY))return IFS_FS_ACCESS;
    const IfsFsHostRuntimeV2 *h=v->h;
    uint8_t layout[512];
    int rc=read_bytes(h,3584,layout,512);if(rc)return rc;
    rc=layout_valid(layout,h->volume_bytes/512);if(rc)return rc;
    if(layout[17]!=9||layout[18]!=3)return IFS_FS_UNSUPPORTED;
    memset(s,0,sizeof(*s));
    s->end=(unsigned)(h->volume_bytes/B)-UNIT;
    for(unsigned j=0;j<3;j++)
        if(le64(layout+24+j*8)!=sb_at(s,j))return IFS_FS_UNSUPPORTED;
    NativeIndex idx={0};NativeFiles *files=NULL;uint8_t *other=NULL;
    Identity identity={0};
    rc=copy(h,layout,sb_at(s,0),&identity,&idx);if(rc)goto done;
    const uint8_t *p=idx.header;
    /* Linux 6.8 performs the compatible 1.3 -> 1.4 member_seq
     * upgrade on a normal writable mount. Report its actual disk version. */
    if((identity.version!=VERSION_BCH&&identity.version!=VERSION_BCH+1)||
       !identity.seq||identity.first||
       identity.bucket_size!=SECTORS||identity.buckets!=member_buckets(s)||
       identity.buckets>MAX_BUCKETS||le16(p+120)!=8||
       ((le64(p+144)>>12)&65535u)!=SECTORS){rc=IFS_FS_UNSUPPORTED;goto done;}
    /* No degraded or disputed checkpoint is opened by this path. */
    unsigned bytes=idx.header_bytes,type=(unsigned)((le64(p+144)>>2)&63u);
    other=reserve(v,bytes);if(!other){rc=IFS_FS_NO_MEMORY;goto done;}
    for(unsigned i=1;i<3;i++){
        rc=read_bytes(h,sb_at(s,i)*512,other,bytes);if(rc)goto done;
        if(le64(other+8)||le64(other+104)!=sb_at(s,i)||
           le64(other)!=checksum(type,other+16,bytes-16)||
           !equal(p+16,other+16,88)||!equal(p+112,other+112,bytes-112)){
            rc=IFS_FS_CORRUPT;goto done;
        }
    }
    s->timebase=le64(p+128);s->txg=identity.seq;
    memcpy(s->uuid,p+40,32);memcpy(s->uuid+32,identity.member_uuid,16);
    memcpy(s->label,p+72,32);
    files=reserve(v,sizeof(*files));if(!files){rc=IFS_FS_NO_MEMORY;goto done;}
    memset(files,0,sizeof(*files));
    files->metadata[0]=files->metadata[1]=files->metadata[identity.buckets-1]=1;
    for(unsigned at=FIXED;at<bytes;){
        unsigned n=le32(p+at)*8u,kind=le32(p+at+4);
        if(kind==0||kind==9){
            for(unsigned loc=at+8;loc<at+n;loc+=kind==0?8u:16u){
                uint64_t start=le64(p+loc),nr=kind==0?1:le64(p+loc+8);
                for(uint64_t j=start;j<start+nr;j++){
                    if(files->metadata[j]){rc=IFS_FS_CORRUPT;goto done;}
                    files->metadata[j]=1;
                }
            }
        }
        at+=n;
    }
    rc=read_leaf(v,s,&idx,files,4);if(rc)goto done;
    for(unsigned i=0;i<21;i++)if(idx.node[i]){
        unsigned b=(unsigned)idx.bucket[i];
        if(files->metadata[b]||files->kind[b]!=3||files->used[b]!=SECTORS||
           files->generation[b]!=idx.generation[i]){rc=IFS_FS_CORRUPT;goto done;}
        files->metadata[b]=1;
    }
    rc=read_leaf(v,s,&idx,files,1);if(rc)goto done;
    if(!files->root||!idx.node[8]||!idx.node[9]){rc=IFS_FS_CORRUPT;goto done;}
    rc=read_leaf(v,s,&idx,files,2);if(rc)goto done;
    rc=read_leaf(v,s,&idx,files,0);if(rc)goto done;
    for(unsigned i=0;i<files->count;i++){
        if(!s->file[i].len||files->logical[i]!=blocks(s->file[i].size)*8){
            rc=IFS_FS_CORRUPT;goto done;
        }
    }
    unsigned free_blocks=0;
    for(unsigned i=0;i<identity.buckets;i++){
        if(files->kind[i]==4&&files->used[i]!=files->referenced[i]){
            rc=IFS_FS_CORRUPT;goto done;
        }
        if(!files->metadata[i]&&!files->kind[i]&&!files->used[i])free_blocks+=UNIT;
    }
    v->native_free=free_blocks;
    v->native_version=identity.version;
done:
    release(v,files);release(v,other);
    for(unsigned i=0;i<21;i++)release(v,idx.node[i]);
    release(v,idx.header);return rc;
}
