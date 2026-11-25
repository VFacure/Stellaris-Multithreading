"""Map external sample stacks to PE unwind ranges, without claiming symbols."""
import argparse
import bisect
import collections
import json
from pathlib import Path
import pefile


def analyze(path, exe):
    pe = pefile.PE(str(exe), fast_load=True)
    pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_EXCEPTION']])
    ranges = [(x.struct.BeginAddress, x.struct.EndAddress) for x in pe.DIRECTORY_ENTRY_EXCEPTION]
    starts = [a for a, _ in ranges]
    records = [json.loads(line) for line in path.read_text(encoding='utf-8').splitlines()]
    modules = sorted((r['base'], r['base']+r['size'], r['name']) for r in records if r['type']=='module')
    bases = [m[0] for m in modules]
    def label(address):
        i = bisect.bisect_right(bases, address)-1
        if i < 0 or address >= modules[i][1]: return f'unknown!{address:#x}'
        base, _, name = modules[i]
        rva = address-base
        if name.lower() == 'stellaris.exe':
            fi = bisect.bisect_right(starts, rva)-1
            if fi >= 0 and rva < ranges[fi][1]:
                return f'{name}!{ranges[fi][0]:#x}'
        return f'{name}!{rva:#x}'
    threads = {r['tid']:dict(name=r['name'], samples=0, cycles=0,
                           inclusive=collections.Counter(), leaf=collections.Counter())
               for r in records if r['type']=='thread'}
    for row in records:
        if row['type'] != 'sample': continue
        t = threads[row['tid']]
        t['samples'] += 1
        t['cycles'] += row['cycles_since_previous']
        labels = [label(addr) for addr in row['stack']]
        if labels: t['leaf'][labels[0]] += 1
        t['inclusive'].update(set(labels))
    return dict(source=str(path), caveat='Diagnostic suspension samples, biased by scheduling and sampler overhead. Inclusive counts overlap; cycle deltas are per thread, not per stack.',
                threads=[dict(tid=tid, name=t['name'], samples=t['samples'], cycles=t['cycles'],
                              leaf=t['leaf'].most_common(20), inclusive=t['inclusive'].most_common(30))
                         for tid,t in sorted(threads.items(),key=lambda kv:kv[1]['cycles'],reverse=True)],
                end=[r for r in records if r['type']=='end'])

if __name__ == '__main__':
    p=argparse.ArgumentParser()
    p.add_argument('samples',type=Path)
    p.add_argument('--exe',type=Path,default=Path(r'D:\SteamLibrary\steamapps\common\Stellaris\stellaris.exe'))
    p.add_argument('--output',type=Path,required=True)
    args=p.parse_args()
    result=analyze(args.samples,args.exe)
    args.output.write_text(json.dumps(result,indent=2),encoding='utf-8')
    for t in result['threads'][:6]:
        print(t['tid'],t['name'],t['cycles'],'cycles',t['leaf'][:4])
