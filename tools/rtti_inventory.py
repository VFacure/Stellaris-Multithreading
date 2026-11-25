"""Recover MSVC x64 RTTI vtable candidates using validated image-relative COLs."""
import argparse
import json
import re
import struct
from pathlib import Path
from binary_query import Binary


def inventory(binary, pattern):
    descriptors = {}
    for m in re.finditer(rb'\.\?A[UV][\x20-\x7e]+?\x00', binary.data):
        name=m.group()[:-1].decode()
        if re.search(pattern,name,re.I):
            descriptors[binary.pe.get_rva_from_offset(m.start())-16] = name
    cols = {}
    for sec in binary.pe.sections:
        if sec.Characteristics & 0x20000000: continue
        raw=sec.get_data()
        for off in range(0,len(raw)-23,4):
            sig, offset, cd_offset, type_rva, hierarchy, self_rva = struct.unpack_from('<6I',raw,off)
            if sig==1 and self_rva==sec.VirtualAddress+off and type_rva in descriptors:
                cols[self_rva]=dict(type=descriptors[type_rva], subobject_offset=offset,
                                    construction_displacement=cd_offset, hierarchy_rva=hex(hierarchy), col_rva=hex(self_rva))
    results=[]
    base=binary.pe.OPTIONAL_HEADER.ImageBase
    for sec in binary.pe.sections:
        if sec.Characteristics & 0x20000000: continue
        raw=sec.get_data()
        for off in range(0,len(raw)-15,8):
            ptr=struct.unpack_from('<Q',raw,off)[0]
            if ptr-base not in cols: continue
            funcs=[]
            for pos in range(off+8,min(off+8+8*32,len(raw)-7),8):
                rva=struct.unpack_from('<Q',raw,pos)[0]-base
                if not any(s.Characteristics & 0x20000000 and s.VirtualAddress <= rva < s.VirtualAddress+s.Misc_VirtualSize for s in binary.pe.sections): break
                funcs.append(hex(rva))
            if funcs:
                results.append(dict(**cols[ptr-base],vtable_rva=hex(sec.VirtualAddress+off+8),functions=funcs))
    return results

if __name__=='__main__':
    p=argparse.ArgumentParser()
    p.add_argument('--exe',default=r'D:\SteamLibrary\steamapps\common\Stellaris\stellaris.exe')
    p.add_argument('--pattern',default='ParallelFor|Modifier|Economic|Pathfind|Task')
    p.add_argument('--output',type=Path,required=True)
    args=p.parse_args()
    result=inventory(Binary(args.exe),args.pattern)
    args.output.write_text(json.dumps(result,indent=2),encoding='utf-8')
    print(f'Recovered {len(result)} vtable candidates')
    print('\n'.join(f"{r['vtable_rva']} {r['type'][:170]} {r['functions'][:4]}" for r in result[:12]))
