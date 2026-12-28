/* SPDX-License-Identifier: GPL-3.0-or-later
 * The clean journal section is the checkpoint. On a clean mount the
 * native recovery path loads these roots without any log replay.
 */
static uint8_t *entry(uint8_t *p,unsigned kind,unsigned tree,unsigned level,unsigned words)
{
    p16(p,words);p[2]=(uint8_t)tree;p[3]=(uint8_t)level;p[4]=(uint8_t)kind;
    return p+8+8*words;
}
static unsigned clean_field(const State *s,const Metadata *m,uint8_t *base)
{
    p32(base+4,6);p64(base+16,s->txg);
    uint8_t *p=base+24;
    p64(p+8,m->nfiles+1);p=entry(p,5,1,0,1);
    p=entry(p,5,2,0,1);
    for(unsigned i=0;i<4;i++)p=entry(p,5,0,i,1);
    for(unsigned i=2;i<=4;i++){
        if(i!=2)p64(p+8,m->usage[i][1]);
        p[16]=(uint8_t)i;p[17]=1;p[18]=1;
        p=entry(p,6,0,0,2);
    }
    for(unsigned i=0;i<5;i++)
        for(unsigned j=0;j<3;j++)p64(p+32+24*i+8*j,m->usage[i][j]);
    p=entry(p,8,0,0,33);
    p64(p+16,1);p=entry(p,7,0,0,2);
    p[8]=1;p64(p+16,1);p=entry(p,7,0,0,2);
    for(unsigned i=0;i<TREES;i++){
        uint8_t *k=p+8;unsigned id=ids[i];
        full_key(k,11,18,UINT64_MAX,UINT64_MAX,UINT32_MAX,0);
        p64(k+48,node_seq(s,id));p16(k+56,m->written[i]);
        p64(k+80,((uint64_t)root_bucket(s,i)*SECTORS<<4)|1);
        p=entry(p,1,id,0,11);
    }
    unsigned size=(unsigned)(p-base);p32(base,size/8);return size;
}
/* A flush entry with no pending mutations mirrors the same root
 * records in the active journal. Stage it with the new trees in
 * disjoint buckets before changing any superblock. */
static int log_record(Volume *v,const State *s,const Metadata *m,int verify)
{
    uint8_t j[B]={0};
    unsigned n=clean_field(s,m,j+32)-24;
    p64(j+16,le64(s->uuid)^UINT64_C(0x245235c1a3625032));
    p64(j+24,s->txg);p32(j+32,VERSION_BCH);p32(j+36,1);
    p32(j+40,n/8);p32(j+44,0);p64(j+48,s->txg);
    p64(j,checksum(1,j+16,40+n));
    return page_io(v,(uint64_t)log_bucket(s)*NODE,j,B,verify);
}
static void label_bytes(const State *s,unsigned index,const Metadata *m,uint8_t *p)
{
    memset(p,0,B);
    p16(p+16,VERSION_BCH);p16(p+18,VERSION_BCH);
    memcpy(p+24,magic,16);memcpy(p+40,s->uuid,32);memcpy(p+72,s->label,32);
    p64(p+104,sb_at(s,index));p64(p+112,s->txg);
    p16(p+120,8);p[123]=1;
    p64(p+128,s->timebase);p32(p+140,1);
    /* One replica, 8% GC reserve, CRC32C metadata and directory hash,
     * uncompressed and unchecksummed single-device data pointers. */
    p64(p+144,UINT64_C(0x0111010080000107)|((uint64_t)SECTORS<<12));
    p64(p+152,UINT64_C(0x111c100));p64(p+168,UINT64_C(0xfa30000000));
    p64(p+176,UINT64_C(0x100000064));p64(p+184,VERSION_BCH);
    p64(p+208,0x78a80);p64(p+224,15);
    memcpy(p+240,magic,16);p[257]=9;p[258]=3;
    for(unsigned i=0;i<3;i++)p64(p+264+8*i,sb_at(s,i));
    uint8_t *a=p+FIXED;
    p32(a,17);p32(a+4,11);p16(a+8,120);
    uint8_t *member=a+16;
    memcpy(member,s->uuid+32,16);
    p64(member+16,member_buckets(s));p16(member+26,SECTORS);
    p64(member+32,s->timebase/1000000000u);p64(member+40,0x600e0000);
    a+=136;
    p32(a,8);p32(a+4,1);memcpy(a+8,member,56);a+=64;
    p32(a,3);p32(a+4,9);p64(a+8,log_bucket(s));p64(a+16,JOURNAL);a+=24;
    p32(a,3);p32(a+4,3);
    for(unsigned i=0;i<3;i++){a[8+3*i]=(uint8_t)(i+2);a[9+3*i]=1;}
    a+=24;
    a+=clean_field(s,m,a);
    p32(p+124,(unsigned)(a-p-FIXED)/8);
    p64(p,checksum(1,p+16,(unsigned)(a-p-16)));
}
static int write_copies(Volume *v,const State *s,const Metadata *m,unsigned mask)
{
    uint8_t sb[B];
    for(unsigned i=0;i<3;i++)if(mask&(1u<<i)){
        label_bytes(s,i,m,sb);
        int rc=page_io(v,sb_at(s,i)*512,sb,B,0);if(rc)return rc;
        rc=barrier(v);if(rc)return rc;
    }
    return 0;
}
static int publish(Volume *v,State *s,int initial)
{
    if(s->txg>=UINT32_MAX)return IFS_FS_NO_SPACE;
    s->txg++;
    Metadata *m=reserve(v,sizeof(*m));if(!m)return IFS_FS_NO_MEMORY;
    int rc=account(s,m);
    if(!rc&&initial){
        uint8_t sb[B]={0};
        for(unsigned i=0;!rc&&i<3;i++)rc=page_io(v,sb_at(s,i)*512,sb,B,0);
        if(!rc)rc=barrier(v);
        for(unsigned j=2;!rc&&j<META;j++)rc=page_io(v,(uint64_t)j*NODE,m->node,NODE,0);
    }
    if(!rc)rc=roots(v,s,m,0);
    if(!rc)rc=log_record(v,s,m,0);
    if(!rc&&initial){
        uint8_t sb[B];label_bytes(s,0,m,sb);
        rc=page_io(v,3584,sb+240,512,0);
    }
    if(!rc)rc=barrier(v);
    if(!rc){
        v->dirty=2;
        rc=write_copies(v,s,m,7);
        if(!rc)v->dirty=0;
    }
    release(v,m);return rc;
}
static int geometry(const IfsFsHostRuntimeV2 *h)
{
    return h->volume_bytes>=128u*1024*1024&&h->volume_bytes<=(UINT64_C(2)<<30)&&
        h->logical_sector_bytes<=B&&!(h->volume_bytes%NODE);
}
static int make_volume(const IfsFsHostRuntimeV2 *h,uint32_t variant,const char *label,uint32_t flags)
{
    if(!ifs_fs_host_v2_valid(h))return IFS_FS_INVALID;
    if(h->capabilities&IFS_FS_HOST_READ_ONLY)return IFS_FS_ACCESS;
    if(!geometry(h)||variant!=VERSION_BCH||flags)return IFS_FS_UNSUPPORTED;
    Volume v={.h=h};
    State *s=reserve(&v,sizeof(*s));if(!s)return IFS_FS_NO_MEMORY;
    memset(s,0,sizeof(*s));
    s->end=(unsigned)(h->volume_bytes/B)-UNIT;
    s->timebase=h->realtime_ns?h->realtime_ns(h->context):0;
    int rc=0;
    if(label)for(unsigned i=0;label[i];i++){
        if(i>=31||label[i]<32||label[i]>126){rc=IFS_FS_INVALID;break;}
        s->label[i]=label[i];
    }
    if(!rc)rc=ifs_fs_host_random_bytes_v2(h,s->uuid,sizeof(s->uuid));
    for(unsigned i=0;i<48;i+=16){
        s->uuid[i+6]=(s->uuid[i+6]&15)|64;
        s->uuid[i+8]=(s->uuid[i+8]&63)|128;
    }
    if(!rc)rc=publish(&v,s,1);
    release(&v,s);
    uint32_t actual=0;
    if(!rc)rc=probe(h,&actual);
    return rc?rc:actual==variant?0:IFS_FS_CORRUPT;
}
static int profile(IfsFsFormatProfileV2 *p)
{
    if(!p||p->structure_bytes<sizeof(*p))return IFS_FS_INVALID;
    *p=(IfsFsFormatProfileV2){.structure_bytes=sizeof(*p),
        .flags=IFS_FS_FORMAT_REQUIRE_CHECK|IFS_FS_FORMAT_ACCEPTS_LABEL,
        .format_variant=VERSION_BCH,.probe_variant=VERSION_BCH,.layout=IFS_FS_LAYOUT_MULTI_EXTENT,
        .minimum_bytes=128u<<20,.recommended_bytes=512u<<20,.maximum_bytes=UINT64_C(2)<<30,
        .exact_block_bytes=B};
    return 0;
}
static const IfsFsFormatProfileOpsV2 format_ops={
    .header={2,sizeof(format_ops),IFS_FS_GROUP_FORMAT_PROFILE,0,IFS_FS_FORMAT_PROFILE_DEFAULT},
    .get_default=profile};
