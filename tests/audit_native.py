# SPDX-License-Identifier: GPL-3.0-or-later
"""Audit the native clean section and root nodes of disposable test images."""
import sys
from struct import unpack_from

def get(data, offset, size=8):
    return unpack_from({1:"<B",2:"<H",4:"<I",8:"<Q"}[size], data, offset)[0]

def audit(image):
    def read(at, length):
        image.seek(at)
        data = image.read(length)
        assert len(data) == length
        return data
    head = read(4096, 752)
    size = get(head,124,4)*8
    assert 0 < size <= 1 << 20
    print("Header", head[:296].hex())
    fields = read(4096 + 752, size)
    start = 0
    while start < size:
        n, kind = unpack_from("<II", fields, start)
        assert 0 < n <= (size - start)//8
        field = fields[start:start+n*8]
        start += n*8
        print("Field",kind,n,field[:256].hex())
        if kind != 6:
            continue
        at = 24
        while at < len(field):
            words, tree, level, tag = unpack_from("<HBBB",field,at)
            end = at + 8 + 8*words
            assert end <= len(field)
            key = field[at+8:end]
            if not tag and not words:
                continue
            print("Entry",tag,tree,level,field[at:end].hex())
            at = end
            if tag != 1 or len(key) != 88 or key[2] != 18:
                continue
            sector = (get(key,80) >> 4) & ((1<<44)-1)
            written = get(key,56,2)
            assert 0 < written <= 2048
            node = read(sector*512, written*512)
            assert get(node,136) == get(key,48)
            assert get(node,16) == get(head,40) ^ 0x90135c78b99e07f5
            print("Root",tree,sector,written,node[:160].hex())
            off = 0
            while off < len(node):
                bset = off + (16 if off else 136)
                length = get(node,bset+22,2)*8
                stop = bset + 24 + length
                assert stop <= len(node)
                print("Bset",tree,off,length,node[bset+24:min(stop,bset+24+768)].hex())
                unit = get(head,120,2)*512
                off = (stop + unit - 1)//unit*unit
            assert off == len(node)

if __name__ == "__main__":
    with open(sys.argv[1],"rb") as image:
        audit(image)
