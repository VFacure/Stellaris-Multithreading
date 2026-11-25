"""Map std::function target-type leaves to parallel callback candidates.

Unlike class COL RTTI, std::function retains target_type metadata for non-
polymorphic reference_wrappers. MSVC's six-slot _Func_base layout is corroborated
by the local copy/move/call stubs; candidates still require manual validation.
"""
import argparse
import json
import re
import struct
from pathlib import Path
from binary_query import Binary, SUPPORTED_SHA256

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe',default=r'D:\SteamLibrary\steamapps\common\Stellaris\stellaris.exe')
    parser.add_argument('--expected-sha256',default=SUPPORTED_SHA256)
    parser.add_argument('--output',type=Path,required=True,
                        help='Build-specific JSON output; does not alter runtime support')
    args=parser.parse_args()
    try:
        b=Binary(args.exe,expected_sha256=args.expected_sha256)
    except ValueError as exc:
        parser.exit(2,f'{exc}\n')
    base=b.pe.OPTIONAL_HEADER.ImageBase
    types={}
    for m in re.finditer(rb'\.\?AV[\x20-\x7e]+?\x00',b.data):
        name=m.group()[:-1].decode()
        if 'SPdxParallelFor@' in name:
            types[b.pe.get_rva_from_offset(m.start())-16]=name
    leaves={}
    for s in b.pe.sections:
        if not s.Characteristics&0x20000000:continue
        for m in re.finditer(rb'\x48\x8d\x05(....)\xc3',s.get_data(),re.S):
            rva=s.VirtualAddress+m.start()
            target=rva+7+struct.unpack('<i',m.group(1))[0]
            if target in types:leaves[rva]=dict(type_rva=hex(target),type=types[target])
    result=[]
    def executable(rva):
        return any(s.Characteristics&0x20000000 and s.VirtualAddress<=rva<s.VirtualAddress+s.Misc_VirtualSize for s in b.pe.sections)
    for s in b.pe.sections:
        if s.Characteristics&0x20000000:continue
        raw=s.get_data()
        for off in range(24,len(raw)-23,8):
            ptr=struct.unpack_from('<Q',raw,off)[0]-base
            if ptr not in leaves:continue
            slots=[x-base for x in struct.unpack_from('<6Q',raw,off-24)]
            if not all(executable(x) for x in slots):continue
            invoke=slots[2]
            code=b.read(invoke,16)
            kernel=None
            # Common reference_wrapper<void()> forwarding stub:
            # mov rcx,[rcx+8]; jmp rel32
            if code.startswith(b'\x48\x8b\x49\x08\xe9'):
                kernel=invoke+9+struct.unpack_from('<i',code,5)[0]
            result.append(dict(**leaves[ptr],vtable_rva=hex(s.VirtualAddress+off-24),
                               type_leaf_rva=hex(ptr),invoke_rva=hex(invoke),
                               kernel_rva=hex(kernel) if kernel is not None else None,
                               slots=[hex(x) for x in slots],status='static candidate; no runtime measurements'))
    output=args.output
    output.parent.mkdir(parents=True,exist_ok=True)
    output.write_text(json.dumps(result,indent=2),encoding='utf-8')
    print(f'{len(types)} parallel types; {len(leaves)} type-return leaves; {len(result)} candidate callable tables')
    for r in result[:5]:print(r['invoke_rva'],r['kernel_rva'],r['type'][:140])

if __name__=='__main__':main()
