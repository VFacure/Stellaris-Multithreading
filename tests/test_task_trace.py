"""Trace protocol/analysis tests and an owned-process read-only capture fixture."""
import ctypes
import json
from pathlib import Path
import struct
import subprocess
import sys
import unittest

ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/'tools'))
from capture_task_trace import HEADER,RECORD,MAGIC,CAPACITY,decode_snapshots,capture
from analyze_task_trace import summarize

# Child processes never open a console window: started from a parent without a console (a hidden shell), each
# console program would get its own window on the screen. With a console, children share it as usual.
NO_WINDOW = (subprocess.CREATE_NO_WINDOW if sys.platform == 'win32' and not ctypes.windll.kernel32.GetConsoleWindow()
             else 0)
FIXTURE=Path(sys.argv.pop(1)).resolve() if len(sys.argv)>1 else ROOT/'build/task_trace_test.exe'

def snapshot(records,claimed=None,features_high=0):
    count=len(records) if claimed is None else claimed
    h=HEADER.pack(MAGIC,1,64,CAPACITY,1000,77,16,0,count,0,1,features_high)
    return h+b''.join(RECORD.pack(*record) for record in records)

def event(state=2,sequence=1,start=10,end=20):return (state,1,99,0,sequence,start,end,0,0,0)

class TraceTests(unittest.TestCase):
    def test_only_previously_complete_records(self):
        a=snapshot([event(state=1),event(sequence=2)])
        b=snapshot([event(),event(sequence=2)])
        result=decode_snapshots(a,b,2,77)
        self.assertEqual([e['sequence'] for e in result['events']],[2])
        self.assertEqual(result['slots_not_complete_in_first_snapshot'],1)

    def test_payload_comes_from_second_snapshot(self):
        result=decode_snapshots(snapshot([event(start=999)]),snapshot([event()]),1,77)
        self.assertEqual(result['events'][0]['start'],10)

    def test_corruption_reuse_and_wrong_host_rejected(self):
        good=snapshot([event()])
        for bad in [snapshot([event(state=1)]),snapshot([event(sequence=2)]),snapshot([event(end=0)])]:
            with self.assertRaises(ValueError):decode_snapshots(good,bad,1,77)
        with self.assertRaises(ValueError):decode_snapshots(good,good,1,78)
        with self.assertRaises(ValueError):decode_snapshots(good,b'x'*len(good),1,77)

    def test_feature_mask_high_half_is_not_dropped(self):
        result=decode_snapshots(snapshot([]),snapshot([]),0,77)
        self.assertEqual(result['header']['requested_features'],16)
        wide=snapshot([],features_high=1<<8)
        self.assertEqual(decode_snapshots(wide,wide,0,77)['header']['requested_features'],(1<<40)|16)
        with self.assertRaises(ValueError):decode_snapshots(snapshot([]),wide,0,77)

    def test_empty_capture(self):
        result=decode_snapshots(snapshot([]),snapshot([]),0,77)
        summary=summarize(result)
        self.assertEqual(summary['completed_records'],0)
        self.assertEqual(summary['mean_overlapping_thread_spans'],0)

    def test_nested_and_overlapping_spans_not_double_counted(self):
        trace=decode_snapshots(snapshot([]),snapshot([]),0,77)
        trace['events']=[dict(sequence=1,task=7,thread_id=1,start=0,end=10),
                         dict(sequence=2,task=6,thread_id=1,start=2,end=8),
                         dict(sequence=3,task=1,thread_id=2,start=5,end=15)]
        result=summarize(trace)
        self.assertEqual(result['observed_window_ms'],15)
        self.assertEqual(result['observed_union_ms'],15)
        self.assertEqual(result['summed_thread_span_ms'],20)
        self.assertEqual(result['max_overlapping_thread_spans'],2)
        self.assertAlmostEqual(result['mean_overlapping_thread_spans'],4/3)
        self.assertEqual(result['tasks'][1]['name'],'modifier_range_b')
        self.assertEqual(result['tasks'][1]['calls'],1)
        self.assertEqual(result['tasks'][2]['name'],'modifier_flush')
        self.assertEqual(sum(t['inclusive_span_sum_ms'] for t in result['tasks']),26)

    def test_adjacent_spans_and_duplicates(self):
        trace=decode_snapshots(snapshot([]),snapshot([]),0,77)
        trace['events']=[dict(sequence=1,task=1,thread_id=1,start=0,end=5),
                         dict(sequence=2,task=1,thread_id=2,start=5,end=10)]
        self.assertEqual(summarize(trace)['max_overlapping_thread_spans'],1)
        trace['events'][1]['sequence']=1
        with self.assertRaises(ValueError):summarize(trace)

    def test_owned_process_capture(self):
        # This is the project's tiny test executable, never Stellaris.
        child=subprocess.Popen([str(FIXTURE),'--fixture'],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True, creationflags=NO_WINDOW)
        try:
            ready=child.stdout.readline().strip()
            self.assertEqual(ready,f'READY {child.pid}')
            trace=capture(child.pid,FIXTURE)
            self.assertEqual(trace['completed_records'],400)
            self.assertEqual(trace['header']['dropped'],0)
            self.assertEqual(len({e['sequence'] for e in trace['events']}),400)
            summary=summarize(trace)
            self.assertEqual(summary['threads_observed'],4)
            private=ROOT/'research/private'
            (private/'task_trace_fixture.json').write_text(json.dumps(trace,indent=2),encoding='utf-8')
            (private/'task_trace_fixture_summary.json').write_text(json.dumps(summary,indent=2),encoding='utf-8')
        finally:
            child.communicate('exit\n',timeout=10)
        self.assertEqual(child.returncode,0)

if __name__=='__main__':unittest.main()
