"""Summarize paired synthetic comparator trials; no inferred game speedup."""
import argparse
import csv
from collections import defaultdict
import json
import math
from pathlib import Path
import statistics

def summarize(path):
    groups=defaultdict(lambda:defaultdict(dict))
    with path.open(newline='',encoding='utf-8') as source:
        for row in csv.DictReader(source):
            key=(int(row['bytes']),int(row['left_alignment']),int(row['right_alignment']),row['case'])
            trial=int(row['trial']);value=float(row['ns_per_call']);iterations=int(row['iterations'])
            if not math.isfinite(value) or value<=0 or iterations<=0:raise ValueError('Invalid sample')
            samples=groups[key][row['implementation']]
            if trial in samples:raise ValueError('Duplicate sample')
            samples[trial]=value
    scenarios=[]
    for key,methods in groups.items():
        native=methods.get('native')
        if not native or len(native)<3:raise ValueError('Insufficient native trials')
        results={}
        for method,samples in methods.items():
            if samples.keys()!=native.keys():raise ValueError('Unpaired implementation trials')
            values=list(samples.values());quartiles=statistics.quantiles(values,n=4,method='inclusive')
            ratios=[native[t]/samples[t] for t in native]
            results[method]=dict(median_ns=statistics.median(values),min_ns=min(values),max_ns=max(values),
                                 q1_ns=quartiles[0],q3_ns=quartiles[2],
                                 median_paired_speedup_vs_native=statistics.median(ratios),trials=len(values))
        scenarios.append(dict(bytes=key[0],left_alignment=key[1],right_alignment=key[2],case=key[3],methods=results))
    if not scenarios:raise ValueError('Empty benchmark')
    return dict(schema_version=1,scenario_count=len(scenarios),scenarios=scenarios,
                limits='Synthetic warmed input rings, not a measured Stellaris workload. Timings include harness and indirect-call costs. Hooked measurements include the installed MinHook path. Background activity and code placement affect results. Medians and quartiles are descriptive, not confidence intervals. No weighted overall performance or game speedup is inferred.')

if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('csv',type=Path);parser.add_argument('--output',type=Path,required=True)
    args=parser.parse_args();result=summarize(args.csv)
    args.output.write_text(json.dumps(result,indent=2),encoding='utf-8')
    print(f"Summarized {result['scenario_count']} synthetic comparator scenarios; no game performance estimate.")
