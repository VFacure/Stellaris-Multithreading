"""The script watch log gets each event's mod, against the invented mods in tests/fixtures/mods."""

import unittest
from pathlib import Path

from msp.mod_index import build_index
from msp.script_watch import annotate

FIXTURES = Path(__file__).parent / "fixtures" / "mods"

# The extension's report, as script_watch.cpp writes it in game (no mod column, and the hint).
LOG = """script_watch: game days 31-60 (30 days): 3 events ran, 41 runs and 2.5 ms a day in all
  (each event's mod and Workshop id: python -m msp script-watch stellaris_mt_script.log)
  by time per day:
   1. ALPHA.2                                           1 runs/day      1.84 ms/day (trigger 0.02 ms, run 1.82 ms)
   2. base.1                                           20 runs/day      0.50 ms/day (trigger 0.30 ms, run 0.20 ms)
  by runs per day:
   1. base.1                                           20 runs/day      0.50 ms/day (trigger 0.30 ms, run 0.20 ms)
   2. nobody.9                                         20 runs/day      0.10 ms/day (trigger 0.10 ms, run 0.00 ms)
   3. (unnamed)                                         1 runs/day      0.01 ms/day (trigger 0.01 ms, run 0.00 ms)
"""


class ScriptWatchTest(unittest.TestCase):
    def test_each_event_gets_its_mod(self):
        index = build_index(FIXTURES / "documents", FIXTURES / "game")
        lines = annotate(LOG, index).splitlines()
        self.assertFalse(any("python -m msp" in line for line in lines), "the hint is dropped")
        self.assertEqual(lines[0], LOG.splitlines()[0], "the header is kept")
        rows = {line.split()[1] + "#" + str(i): line for i, line in enumerate(lines) if line.strip()[:1].isdigit()}
        by_id = {}
        for key, line in rows.items():
            by_id.setdefault(key.split("#")[0], []).append(line)
        # an event id matches whatever its case, and a Workshop mod shows its id
        self.assertTrue(by_id["ALPHA.2"][0].endswith(")  Alpha [111]"))
        self.assertTrue(all(line.endswith(")  Stellaris (base game)") for line in by_id["base.1"]))
        self.assertTrue(by_id["nobody.9"][0].endswith(")  (mod not known)"))
        self.assertTrue(by_id["(unnamed)"][0].endswith(")"), "an unnamed row is left as it is")


if __name__ == "__main__":
    unittest.main()
