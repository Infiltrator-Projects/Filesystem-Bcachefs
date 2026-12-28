/* SPDX-License-Identifier: GPL-3.0-or-later
 * Bcachefs 1.3 (rebalance_work), single member, 4 KiB blocks.
 * All on-disk positions are little endian, in 512-byte sectors unless
 * explicitly identified as bytes or bucket indexes.
 */
#include <infiltratr/filesystem_session_v2.h>
#include <stdatomic.h>
void *memcpy(void *,const void *,size_t);
void *memset(void *,int,size_t);
enum {B=4096, UNIT=128, SECTORS=8*UNIT, NODE=UNIT*B, MAX_BUCKETS=4096,
      VERSION_BCH=1027, FILES=NODE/96, NAME_LIMIT=255, RUNS=64,
      TREES=10, JOURNAL=16, META=2+2*JOURNAL, FIRST=(META+2*TREES)*UNIT,
      ROOT_INO=4096, MAX_REFS=NODE/48};
static const uint8_t ids[TREES]={0,1,2,4,8,9,10,11,13,15};
typedef struct {unsigned at,n;} Run;
typedef struct {
    char name[NAME_LIMIT+1];unsigned len,size,count,generation;
    uint64_t stamp;
    Run run[RUNS];
} File;
typedef struct {
    uint8_t uuid[48];char label[32];
    uint64_t timebase,txg;unsigned end;
    File file[FILES];
} State;
typedef struct {
    IfsFsHostRuntimeV2 runtime;const IfsFsHostRuntimeV2 *h;
    IfsFsSessionLinkV2 session;
    State *state;void *plan;unsigned dirty,stale,file_id,buffered,native,native_free,native_version;
    uint8_t *cache;
} Volume;
static unsigned blocks(unsigned n){return (n+B-1)/B;}
static void p16(uint8_t *p,unsigned x){p[0]=(uint8_t)x;p[1]=(uint8_t)(x>>8);}
static void p32(uint8_t *p,uint32_t x){p16(p,x);p16(p+2,x>>16);}
static void p64(uint8_t *p,uint64_t x){p32(p,(uint32_t)x);p32(p+4,(uint32_t)(x>>32));}
static void *reserve(const Volume *v,size_t size){return v->h->allocate(v->h->context,size);}
static void release(const Volume *v,void *p){if(p)v->h->release(v->h->context,p);}
static int barrier(const Volume *v){return v->h->flush(v->h->context)?IFS_FS_IO_ERROR:0;}
static int page_io(const Volume *v,uint64_t off,const uint8_t *data,unsigned bytes,int verify)
{
    if(v->h->cancelled&&v->h->cancelled(v->h->context))return IFS_FS_BUSY;
    int rc=verify?0:ifs_fs_host_write_bytes_v2(v->h,off,data,bytes);
    uint8_t temp[B];
    while(!rc&&bytes){
        unsigned n=bytes>B?B:bytes;
        rc=read_bytes(v->h,off,temp,n);
        if(!rc&&!equal(temp,data,n))rc=verify?IFS_FS_CORRUPT:IFS_FS_IO_ERROR;
        off+=n;data+=n;bytes-=n;
    }
    return rc;
}
static unsigned member_buckets(const State *s){return s->end/UNIT+1;}
static unsigned log_bucket(const State *s){return 2+(unsigned)(s->txg&1)*JOURNAL;}
static unsigned root_bucket(const State *s,unsigned index)
{return META+(unsigned)(s->txg&1)*TREES+index;}
static uint64_t sb_at(const State *s,unsigned i)
{return i==0?8:i==1?SECTORS:(uint64_t)s->end*8;}
static int legal(const char *p,unsigned n)
{
    if(!n||n>NAME_LIMIT||(n==1&&*p=='.')||(n==2&&p[0]=='.'&&p[1]=='.'))return 0;
    for(unsigned i=0;i<n;i++)if(p[i]<32||p[i]>126||p[i]=='/')return 0;
    return 1;
}
static unsigned hash_name(const State *s,const File *f)
{
    uint8_t tmp[8+NAME_LIMIT];memcpy(tmp,s->uuid,8);
    memcpy(tmp+8,f->name,f->len);
    uint32_t n=~(uint32_t)checksum(1,tmp,f->len+8);
    return n<2?2:n;
}
static uint8_t *varint(uint8_t *p,uint64_t value)
{
    unsigned n=1;
    while(n<=8&&(value>>(n*7)))n++;
    if(n==9){*p++=255;p64(p,value);return p+8;}
    value=(value<<n)|((1u<<(n-1))-1);
    for(unsigned i=0;i<n;i++)*p++=(uint8_t)(value>>(8*i));
    return p;
}
static void pos(uint8_t *p,uint64_t ino,uint64_t off,uint32_t snap)
{p32(p,snap);p64(p+4,off);p64(p+12,ino);}
static void full_key(uint8_t *p,unsigned words,unsigned kind,uint64_t ino,
                     uint64_t off,uint32_t snap,unsigned sectors)
{
    p[0]=(uint8_t)words;p[1]=1;p[2]=(uint8_t)kind;
    p32(p+16,sectors);pos(p+20,ino,off,snap);
}
typedef struct {unsigned start,count,ino,end;} Ref;
typedef struct {unsigned used,kind;uint64_t lru;} Bucket;
typedef struct {
    Bucket buckets[MAX_BUCKETS];
    Ref ref[MAX_REFS];
    unsigned nref,nfiles,nblocks;
    unsigned dir[FILES],hash[FILES],written[TREES],lru[MAX_BUCKETS],nlru;
    uint64_t usage[5][3];
    unsigned at;uint8_t node[NODE];
} Metadata;
static int record_ref(Metadata *m,unsigned start,unsigned n,unsigned ino,unsigned end)
{
    if(m->nref==MAX_REFS)return IFS_FS_NO_SPACE;
    unsigned i=m->nref;
    while(i&&m->ref[i-1].start>start){m->ref[i]=m->ref[i-1];i--;}
    if((i&&m->ref[i-1].start+m->ref[i-1].count>start)||
       (i<m->nref&&start+n>m->ref[i+1].start))return IFS_FS_CORRUPT;
    m->ref[i]=(Ref){start,n,ino,end};m->nref++;
    Bucket *b=&m->buckets[start/UNIT];
    b->kind=4;b->used+=n*8;
    return 0;
}
static int account(const State *s,Metadata *m)
{
    unsigned nr=member_buckets(s);
    if(nr>MAX_BUCKETS||nr<256)return IFS_FS_UNSUPPORTED;
    memset(m,0,sizeof(*m));
    m->buckets[0]=(Bucket){520,1,0};
    m->buckets[1]=m->buckets[nr-1]=(Bucket){512,1,0};
    for(unsigned j=0;j<JOURNAL;j++)m->buckets[log_bucket(s)+j]=(Bucket){SECTORS,2,0};
    for(unsigned j=0;j<TREES;j++)m->buckets[root_bucket(s,j)]=(Bucket){SECTORS,3,0};
    for(unsigned i=0;i<FILES;i++){
        const File *f=s->file+i;if(!f->len)continue;
        if(!legal(f->name,f->len)||f->size>(uint64_t)s->end*B||f->count>RUNS)return IFS_FS_CORRUPT;
        unsigned hash=hash_name(s,f),j=m->nfiles;
        for(unsigned t=0;t<j;t++){
            const File *a=s->file+m->dir[t];
            if(f->len==a->len&&equal((const uint8_t*)f->name,(const uint8_t*)a->name,f->len))return IFS_FS_CORRUPT;
            if(m->hash[m->dir[t]]==hash)return IFS_FS_UNSUPPORTED;
        }
        m->hash[i]=hash;
        while(j&&m->hash[m->dir[j-1]]>hash){m->dir[j]=m->dir[j-1];j--;}
        m->dir[j]=i;m->nfiles++;
        unsigned logical=0;
        for(j=0;j<f->count;j++){
            Run r=f->run[j];
            if(!r.n||r.at<FIRST||r.at>=s->end||r.n>s->end-r.at)return IFS_FS_CORRUPT;
            while(r.n){
                unsigned n=UNIT-r.at%UNIT;if(n>r.n)n=r.n;
                logical+=n;
                int rc=record_ref(m,r.at,n,ROOT_INO+i+1,logical);if(rc)return rc;
                r.at+=n;r.n-=n;
            }
        }
        if(logical!=blocks(f->size))return IFS_FS_CORRUPT;
        m->nblocks+=logical;
    }
    for(unsigned i=0;i<nr;i++){
        Bucket *b=m->buckets+i;
        uint64_t *u=m->usage[b->kind];
        u[0]++;u[1]+=b->used;
        if(b->used)u[2]+=SECTORS-b->used;
        if(b->kind==4&&b->used<SECTORS){
            b->lru=((uint64_t)b->used<<31)/SECTORS;
            unsigned j=m->nlru++;
            while(j&&m->buckets[m->lru[j-1]].lru>b->lru){m->lru[j]=m->lru[j-1];j--;}
            m->lru[j]=i;
        }
    }
    return 0;
}
