"""Read an already-loaded SMT trace using read-only process access.

Does not launch, inject, suspend, call code in, or write to the target process.
Completed records are append-only. Two snapshots are essential: accept only
records already complete in the first and copy their immutable data from the
second. A single mixed-time ReadProcessMemory copy is not a coherent snapshot.
"""
import argparse
import ctypes as c
from ctypes import wintypes as w
import hashlib
import json
from pathlib import Path
import struct
import pefile

HEADER=struct.Struct('<IIIIQIIQqqiI')
RECORD=struct.Struct('<iIIIQQQQQQ')
MAGIC=0x534d5452
CAPACITY=16384

def header(raw):
    if len(raw)<64:raise ValueError('Truncated trace header')
    names=('magic','version','record_size','capacity','frequency','process_id','requested_features',
           'started','claimed','dropped','initialized','requested_features_high')
    h=dict(zip(names,HEADER.unpack_from(raw)))
    # The 64-bit feature mask travels as two halves, so the header layout is the one version 1 always had.
    h['requested_features']|=h.pop('requested_features_high')<<32
    if (h['magic'],h['version'],h['record_size'],h['capacity'],h['initialized'])!=(MAGIC,1,64,CAPACITY,1):
        raise ValueError('Unsupported or uninitialized trace layout')
    if h['frequency']<=0 or h['claimed']<0 or h['dropped']<0 or h['dropped']>h['claimed']:
        raise ValueError('Invalid trace counters')
    return h

def decode_snapshots(first,second,slots,pid):
    a,b=header(first),header(second)
    stable=('magic','version','capacity','frequency','record_size','process_id','requested_features','started')
    if a['process_id']!=pid or any(a[k]!=b[k] for k in stable):raise ValueError('Trace identity changed')
    if b['claimed']<a['claimed'] or b['dropped']<a['dropped']:raise ValueError('Append-only counters moved backwards')
    if not 0<=slots<=CAPACITY or len(first)!=64+slots*64 or len(second)!=len(first):raise ValueError('Invalid snapshot size')
    events=[]
    for i in range(slots):
        status=struct.unpack_from('<i',first,64+i*64)[0]
        values=RECORD.unpack_from(second,64+i*64)
        if status not in (0,1,2) or values[0] not in (0,1,2):raise ValueError('Unknown record state')
        if status!=2:continue
        state,task,tid,_,sequence,start,end,*_=values
        if state!=2 or sequence!=i+1 or not tid or end<start or start<a['started']:
            raise ValueError('Corrupt or reused completed record')
        events.append(dict(sequence=sequence,task=task,thread_id=tid,start=start,end=end))
    return dict(schema_version=1,header=b,slots_sampled=slots,completed_records=len(events),
                slots_not_complete_in_first_snapshot=slots-len(events),
                allocated_slots_outside_snapshot=max(0,min(b['claimed'],CAPACITY)-slots),events=events,
                limits='Task spans include preemption and waits. Incomplete spans can be executing or abnormally exited. Buffer is finite and never reset; dropped counts expose capacity/clock failures. Instrumentation overhead is not removed.')

class MODULEENTRY32W(c.Structure):
    _fields_=[('dwSize',w.DWORD),('th32ModuleID',w.DWORD),('th32ProcessID',w.DWORD),
              ('GlblcntUsage',w.DWORD),('ProccntUsage',w.DWORD),('modBaseAddr',c.c_void_p),
              ('modBaseSize',w.DWORD),('hModule',c.c_void_p),('szModule',w.WCHAR*256),('szExePath',w.WCHAR*260)]

def capture(pid,module_path):
    kernel=c.WinDLL('kernel32',use_last_error=True)
    kernel.OpenProcess.argtypes=[w.DWORD,w.BOOL,w.DWORD];kernel.OpenProcess.restype=w.HANDLE
    kernel.CloseHandle.argtypes=[w.HANDLE];kernel.CloseHandle.restype=w.BOOL
    kernel.CreateToolhelp32Snapshot.argtypes=[w.DWORD,w.DWORD];kernel.CreateToolhelp32Snapshot.restype=w.HANDLE
    kernel.Module32FirstW.argtypes=[w.HANDLE,c.POINTER(MODULEENTRY32W)];kernel.Module32FirstW.restype=w.BOOL
    kernel.Module32NextW.argtypes=kernel.Module32FirstW.argtypes;kernel.Module32NextW.restype=w.BOOL
    kernel.ReadProcessMemory.argtypes=[w.HANDLE,c.c_void_p,c.c_void_p,c.c_size_t,c.POINTER(c.c_size_t)]
    kernel.ReadProcessMemory.restype=w.BOOL
    process=kernel.OpenProcess(0x10|0x1000,False,pid) # VM_READ | QUERY_LIMITED_INFORMATION
    if not process:raise c.WinError(c.get_last_error())
    try:
        module_path=Path(module_path).resolve(strict=True)
        pe=pefile.PE(str(module_path),fast_load=True)
        try:
            pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_EXPORT']])
            symbols=getattr(pe,'DIRECTORY_ENTRY_EXPORT',None)
            exported=next((x for x in symbols.symbols if x.name==b'SMT_TraceData'),None) if symbols else None
            if not exported or exported.forwarder or pe.FILE_HEADER.Machine!=0x8664:
                raise ValueError('Module does not export supported trace data')
            rva=exported.address
            if rva+64+CAPACITY*64>pe.OPTIONAL_HEADER.SizeOfImage:raise ValueError('Trace export exceeds image')
        finally:pe.close()
        invalid=c.c_void_p(-1).value
        for _ in range(3):
            snapshot=kernel.CreateToolhelp32Snapshot(0x8,pid)
            if snapshot!=invalid or c.get_last_error()!=24:break
        if snapshot==invalid:raise c.WinError(c.get_last_error())
        try:
            row=MODULEENTRY32W();row.dwSize=c.sizeof(row);found=None
            ok=kernel.Module32FirstW(snapshot,c.byref(row))
            while ok:
                if row.szModule.casefold()==module_path.name.casefold():
                    if Path(row.szExePath).resolve()!=module_path:raise ValueError('Loaded module path differs from supplied file')
                    found=(row.modBaseAddr,row.modBaseSize);break
                ok=kernel.Module32NextW(snapshot,c.byref(row))
            if not found:raise ValueError('Requested module is not loaded in this process')
        finally:kernel.CloseHandle(snapshot)
        base,size=found
        if rva+64+CAPACITY*64>size:raise ValueError('Trace export exceeds remote image')
        def read(count):
            raw=c.create_string_buffer(count);got=c.c_size_t()
            if not kernel.ReadProcessMemory(process,base+rva,raw,count,c.byref(got)) or got.value!=count:
                raise c.WinError(c.get_last_error())
            return raw.raw
        initial=header(read(64));slots=min(initial['claimed'],CAPACITY)
        first=read(64+slots*64);second=read(64+slots*64)
        result=decode_snapshots(first,second,slots,pid)
        result['module']=module_path.name
        result['module_file_sha256']=hashlib.sha256(module_path.read_bytes()).hexdigest()
        return result
    finally:kernel.CloseHandle(process)

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('pid',type=int);p.add_argument('--module',type=Path,required=True);p.add_argument('--output',type=Path,required=True)
    args=p.parse_args()
    result=capture(args.pid,args.module)
    args.output.write_text(json.dumps(result,indent=2),encoding='utf-8')
    print(f'Captured {result["completed_records"]} completed task spans; dropped={result["header"]["dropped"]}. No target execution or writes.')

if __name__=='__main__':main()
