"""Summarize observed elapsed task spans without adding overlapping intervals."""
import argparse
from collections import defaultdict
import json
from pathlib import Path
import statistics

TASKS={1:'economic_containers',2:'modifier_pass_a',3:'modifier_pass_b',4:'pathfinding_lookup',5:'ai_update',
       6:'modifier_range_b',7:'modifier_flush'}
# Feature fleet_trace (bit 2048): fleet and ship worker kernels, ids from the build manifest's fleet_trace table.
TASKS.update({101:'ship_daily_self',102:'ship_daily_modifier_check',103:'ship_update_parallel',104:'ship_monthly_self',
              105:'fleet_order_pathfinding',106:'ship_precalc_modifiers',107:'fleet_precalc_modifiers',
              108:'ship_move_update',109:'fleet_move_update',110:'fleet_only_update',111:'ship_move_finalize',
              112:'ship_aura_update',113:'ship_upkeep',114:'fleet_upkeep_state'})

def union(intervals):
    merged=[]
    for start,end in sorted(intervals):
        if end<start:raise ValueError('Negative task duration')
        if end==start:continue
        if merged and start<=merged[-1][1]:merged[-1]=(merged[-1][0],max(end,merged[-1][1]))
        else:merged.append((start,end))
    return merged

def length(intervals):return sum(end-start for start,end in intervals)

def summarize(trace):
    if trace['schema_version']!=1:raise ValueError('Unsupported trace file')
    frequency=trace['header']['frequency']
    if frequency<=0:raise ValueError('Invalid timer frequency')
    events=trace['events'];scale=1000/frequency
    by_thread=defaultdict(list);by_task=defaultdict(list);sequences=set()
    for event in events:
        seq=event['sequence']
        if seq in sequences:raise ValueError('Duplicate trace sequence')
        sequences.add(seq)
        interval=(event['start'],event['end'])
        if interval[1]<interval[0]:raise ValueError('Negative task duration')
        by_thread[event['thread_id']].append(interval);by_task[event['task']].append(interval)
    thread_spans={tid:union(spans) for tid,spans in by_thread.items()}
    all_spans=[span for spans in thread_spans.values() for span in spans]
    combined=union(all_spans)
    window=combined[-1][1]-combined[0][0] if combined else 0
    thread_total=sum(length(spans) for spans in thread_spans.values())
    active=maximum=0
    for _,delta in sorted([(start,1) for start,_ in all_spans]+[(end,-1) for _,end in all_spans]):
        active+=delta;maximum=max(maximum,active)
    tasks=[]
    for task,spans in sorted(by_task.items()):
        durations=sorted((end-start)*scale for start,end in spans)
        tasks.append(dict(task=task,name=TASKS.get(task,f'unknown_{task}'),calls=len(spans),
                          median_span_ms=statistics.median(durations),p95_span_ms=durations[max(0,(95*len(durations)+99)//100-1)],
                          max_span_ms=max(durations),inclusive_span_sum_ms=sum(durations),
                          observed_union_ms=length(union(spans))*scale))
    return dict(completed_records=len(events),threads_observed=len(by_thread),
                observed_window_ms=window*scale,observed_union_ms=length(combined)*scale,
                summed_thread_span_ms=thread_total*scale,
                mean_overlapping_thread_spans=thread_total/window if window else 0,
                max_overlapping_thread_spans=maximum,tasks=tasks,
                dropped=trace['header']['dropped'],
                slots_not_complete_in_first_snapshot=trace['slots_not_complete_in_first_snapshot'],
                allocated_slots_outside_snapshot=trace['allocated_slots_outside_snapshot'],
                limits='Elapsed spans include preemption, waiting and nested engine calls. Per-thread interval union removes nested double counting. Overlap is not CPU utilization, critical-path cost or queue delay. Per-task inclusive totals are not additive. Missing/dropped spans bias results. Compare trace-enabled and trace-disabled game runs to qualify overhead.')

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('trace',type=Path);p.add_argument('--output',type=Path,required=True)
    a=p.parse_args();result=summarize(json.loads(a.trace.read_text(encoding='utf-8')))
    a.output.write_text(json.dumps(result,indent=2),encoding='utf-8')
    print(f'{result["completed_records"]} observed spans; {result["threads_observed"]} threads; maximum span overlap {result["max_overlapping_thread_spans"]}. Not a CPU-utilization measurement.')
