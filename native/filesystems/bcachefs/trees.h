/* SPDX-License-Identifier: GPL-3.0-or-later
 * One checksummed leaf per native tree. Keys use the full bkey format.
 * Extents and backpointers must terminate at the same logical sector.
 */
static int append_key(Metadata *m,unsigned kind,uint64_t ino,uint64_t off,
                      unsigned snap,unsigned sectors,const void *data,unsigned bytes)
{
    unsigned words=5+(bytes+7)/8;
    if(words>255||words*8>NODE-m->at)return IFS_FS_NO_SPACE;
    uint8_t *p=m->node+m->at;
    full_key(p,words,kind,ino,off,snap,sectors);
    if(bytes)memcpy(p+40,data,bytes);
    m->at+=words*8;
    return 0;
}
static int inode_key(const State *s,Metadata *m,unsigned num,const File *f,unsigned hash)
{
    uint8_t value[160]={0};
    p64(value,s->txg);p64(value+8,le64(s->uuid)^(num-ROOT_INO));
    uint64_t mode=f?0100644:0040755;
    p64(value+16,(mode<<36)|(UINT64_C(6)<<31)|((uint64_t)(f?21:22)<<24));
    if(f){p64(value+24,blocks(f->size)*8);p64(value+32,f->size);}
    uint8_t *a=value+48;
    for(unsigned i=0;i<4;i++){a=varint(a,f?f->stamp:0);*a++=0;}
    for(unsigned i=4;i<19;i++)a=varint(a,i==7?(f?f->generation:1):0);
    a=varint(a,f?ROOT_INO:0);a=varint(a,hash);
    if(!f)a=varint(a,1);
    return append_key(m,29,0,num,UINT32_MAX,0,value,(unsigned)(a-value));
}
static int payload_keys(const State *s,Metadata *m)
{
    for(unsigned i=0;i<FILES;i++){
        const File *f=s->file+i;
        unsigned logical=0;
        for(unsigned j=0;j<f->count;j++){
            Run r=f->run[j];
            while(r.n){
                unsigned n=UNIT-r.at%UNIT;if(n>r.n)n=r.n;
                logical+=n;
                uint8_t ptr[8];p64(ptr,((uint64_t)r.at<<7)|1);
                int rc=append_key(m,6,ROOT_INO+i+1,logical*8,UINT32_MAX,n*8,ptr,8);
                if(rc)return rc;
                r.at+=n;r.n-=n;
            }
        }
    }
    return 0;
}
static int reverse_keys(const State *s,Metadata *m)
{
    uint8_t k[32];
    for(unsigned i=0;i<TREES;i++){
        memset(k,0,32);k[0]=ids[i];k[1]=1;k[2]=3;
        p32(k+8,SECTORS);memset(k+12,255,20);
        uint64_t off=(uint64_t)root_bucket(s,i)*SECTORS;
        int rc=append_key(m,28,0,off<<10,0,0,k,32);if(rc)return rc;
    }
    for(unsigned i=0;i<m->nref;i++){
        const Ref *r=m->ref+i;
        memset(k,0,32);k[2]=4;
        p32(k+3,(r->start%UNIT)<<13);p32(k+8,r->count*8);
        pos(k+12,r->ino,r->end*8,UINT32_MAX);
        int rc=append_key(m,28,0,(uint64_t)r->start<<13,0,0,k,32);if(rc)return rc;
    }
    return 0;
}
static int build_keys(const State *s,Metadata *m,unsigned id)
{
    uint8_t k[9+NAME_LIMIT]={0};unsigned nr=member_buckets(s);
    int rc=0;
    switch(id){
    case 0:return payload_keys(s,m);
    case 1:
        rc=inode_key(s,m,ROOT_INO,NULL,0);
        for(unsigned i=0;!rc&&i<FILES;i++)if(s->file[i].len)
            rc=inode_key(s,m,ROOT_INO+1+i,s->file+i,m->hash[i]);
        break;
    case 2:
        for(unsigned j=0;!rc&&j<m->nfiles;j++){
            unsigned i=m->dir[j];const File *f=s->file+i;
            p64(k,ROOT_INO+i+1);k[8]=8;memcpy(k+9,f->name,f->len);
            rc=append_key(m,10,ROOT_INO,m->hash[i],UINT32_MAX,0,k,9+f->len);
        }
        break;
    case 4:
        for(unsigned i=0;!rc&&i<nr;i++){
            const Bucket *b=m->buckets+i;if(!b->kind)continue;
            p64(k,s->txg);p32(k+8,31);k[14]=(uint8_t)b->kind;
            p32(k+16,b->used);p64(k+24,1);p64(k+32,1);p64(k+48,b->lru);
            rc=append_key(m,27,0,i,0,0,k,56);
        }
        break;
    case 8:
        p32(k+4,UINT32_MAX);p64(k+8,ROOT_INO);
        return append_key(m,21,0,1,0,0,k,40);
    case 9:
        p32(k,2);p32(k+16,1);p32(k+20,1);
        return append_key(m,22,0,UINT32_MAX,0,0,k,40);
    case 10:
        for(unsigned j=0;!rc&&j<m->nlru;j++){
            unsigned i=m->lru[j];
            rc=append_key(m,25,UINT64_C(0xffff000000000000)|m->buckets[i].lru,i,0,0,NULL,0);
        }
        break;
    case 11:
        for(unsigned i=0;!rc&&i<nr;){
            if(m->buckets[i].kind){i++;continue;}
            unsigned start=i;
            while(i<nr&&!m->buckets[i].kind)i++;
            rc=append_key(m,25,0,i,0,i-start,NULL,0);
        }
        break;
    case 13:return reverse_keys(s,m);
    case 15:
        p32(k,1);p32(k+4,UINT32_MAX);
        return append_key(m,31,0,1,0,0,k,8);
    default:return IFS_FS_UNSUPPORTED;
    }
    return rc;
}
static uint64_t node_seq(const State *s,unsigned tree)
{return (s->txg<<8)|(tree+1);}
static int roots(Volume *v,const State *s,Metadata *m,int verify)
{
    for(unsigned i=0;i<TREES;i++){
        unsigned id=ids[i];
        uint8_t *p=m->node;memset(p,0,NODE);m->at=160;
        p64(p+16,le64(s->uuid)^UINT64_C(0x90135c78b99e07f5));
        p64(p+24,((uint64_t)(uint32_t)s->txg<<32)|256|id);
        memset(p+52,255,20);
        p[80]=3;p[81]=6;p[82]=64;p[83]=64;p[84]=32;
        p64(p+136,node_seq(s,id));p64(p+144,s->txg);
        p32(p+152,1);p16(p+156,VERSION_BCH);
        int rc=build_keys(s,m,id);if(rc)return rc;
        p16(p+158,(m->at-160)/8);
        p64(p,checksum(1,p+16,m->at-16));
        m->written[i]=blocks(m->at)*8;
        rc=page_io(v,(uint64_t)root_bucket(s,i)*NODE,p,m->written[i]*512,verify);
        if(rc)return rc;
    }
    return 0;
}
