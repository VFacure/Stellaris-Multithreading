"""Mod index tests against small invented mods in tests/fixtures/mods.

The fixture's mod list is: alpha, a descriptor that does not exist, beta, and a descriptor whose folder is gone.
Descriptor paths are relative to the fixture's documents folder, so the tests run from any checkout location.
"""

import tempfile
import unittest
from pathlib import Path

from msp.mod_index import ModIndex, build_index

FIXTURES = Path(__file__).parent / "fixtures" / "mods"


class ModIndexTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.index = build_index(FIXTURES / "documents", FIXTURES / "game")

    def test_definers_out_of_load_order_would_pick_the_wrong_winner(self):
        definers = self.index.definitions("on_actions", "on_monthly_pulse")
        self.assertEqual([d.mod.name for d in definers], ["Stellaris (base game)", "Alpha", "Beta"])
        self.assertEqual([d.mod.position for d in definers], [-1, 0, 2])
        self.assertEqual(definers[1].file, "common/on_actions/alpha_on_actions.txt")
        self.assertEqual(definers[1].line, 1)

    def test_event_id_inside_block_is_missed_or_confused_with_nested_ids(self):
        definers = self.index.definitions("event", "ALPHA.1")
        self.assertEqual([(d.mod.name, d.file, d.line) for d in definers], [("Alpha", "events/alpha_events.txt", 6)])
        self.assertEqual(self.index.definitions("event", "nested_not_an_event"), [])
        self.assertEqual([d.mod.name for d in self.index.definitions("namespace", "alpha")], ["Alpha"])

    def test_common_folder_nested_or_without_a_table_entry_is_not_indexed(self):
        # governments/civics is one level deeper than most folders; its keys still belong to kind "governments".
        definers = self.index.definitions("governments", "civic_alpha")
        self.assertEqual([(d.mod.name, d.file) for d in definers], [("Alpha", "common/governments/civics/alpha_civics.txt")])

    def test_template_named_by_its_key_field_is_not_indexed(self):
        definers = self.index.definitions("component_templates", "ALPHA_GUN")
        self.assertEqual([(d.mod.name, d.line) for d in definers], [("Alpha", 2)])

    def test_definitions_follow_mod_order_instead_of_file_order_or_keep_replaced_files(self):
        # Beta loads after Alpha, but Alpha's zz_ file is read after Beta's aa_ file, so Alpha's definition wins.
        contested = self.index.definitions("scripted_triggers", "is_contested")
        self.assertEqual([d.mod.name for d in contested], ["Beta", "Alpha"])
        # Every copy of shared_triggers.txt but Beta's is replaced, so only Beta's definition exists in the game.
        shared = self.index.definitions("scripted_triggers", "is_shared")
        self.assertEqual([d.mod.name for d in shared], ["Beta"])

    def test_braces_in_a_comment_shift_the_depth(self):
        definers = self.index.definitions("on_actions", "after_comment_on_action")
        self.assertEqual([(d.mod.name, d.line) for d in definers], [("Alpha", 6)])

    def test_braces_in_a_multiline_string_shift_the_depth(self):
        definers = self.index.definitions("on_actions", "after_string_on_action")
        self.assertEqual([(d.mod.name, d.line) for d in definers], [("Alpha", 17)])
        self.assertEqual(self.index.definitions("on_actions", "inline_script"), [])
        self.assertEqual([w for w in self.index.warnings if "alpha_on_actions" in w], [])

    def test_missing_mod_crashes_instead_of_warning(self):
        self.assertEqual([m.name for m in self.index.mods], ["Stellaris (base game)", "Alpha", "Beta"])
        self.assertEqual(len(self.index.warnings), 2)
        self.assertIn("mod/missing.mod", self.index.warnings[0])
        self.assertIn("no_such_folder", self.index.warnings[1])

    def test_file_owners_misses_a_shipper_or_a_path_spelling(self):
        owners = self.index.file_owners("Common\\Scripted_Triggers\\shared_triggers.txt")
        self.assertEqual([m.name for m in owners], ["Stellaris (base game)", "Alpha", "Beta"])

    def test_saved_index_loses_definitions(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "index.json"
            self.index.save(path)
            loaded = ModIndex.load(path)
        self.assertEqual(loaded.mods, self.index.mods)
        self.assertEqual(loaded.warnings, self.index.warnings)
        for kind, key in [("on_actions", "on_monthly_pulse"), ("event", "alpha.2")]:
            self.assertEqual(loaded.definitions(kind, key), self.index.definitions(kind, key))
        self.assertEqual(loaded.by_prefix("on_actions", "after_"), self.index.by_prefix("on_actions", "after_"))


if __name__ == "__main__":
    unittest.main()
