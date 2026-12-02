"""Node names to owners, against the invented mods in tests/fixtures/mods (base game, then Alpha, then Beta)."""

import unittest
from pathlib import Path

from msp.attribution import _owned, attribute
from msp.mod_index import Definition, Mod, build_index
from msp.node_names import classify

FIXTURES = Path(__file__).parent / "fixtures" / "mods"


class AttributionTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.index = build_index(FIXTURES / "documents", FIXTURES / "game")

    def owner(self, name, root=True, truncated=False):
        attribution = attribute(classify(name, root=root, truncated=truncated), self.index)
        return attribution.owner.name if attribution.owner else None, attribution.confidence

    def test_names_resolve_to_the_wrong_owner_or_none(self):
        base = "Stellaris (base game)"
        cases = [
            # event ids hold a dot, so the key is namespace and number, not the first part
            (("event.ALPHA.1.immediate.effect",), ("Alpha", "exact")),
            # the profiler's category is not the folder name, with and without a table entry
            (("job.alpha_job.weight",), ("Alpha", "exact")),
            (("decision.decision_base.potential",), (base, "exact")),
            # component templates are named by their key field
            (("triggered_ship_modifiers.ALPHA_GUN.component_template",), ("Alpha", "exact")),
            # bare names: an on_action at the root, a scripted trigger below it, a built-in nowhere
            (("is_contested", False), ("Alpha", "exact")),
            (("always", False), (None, "none")),
            # a game rule printed in CamelCase is defined in snake_case; other engine code is the base game's
            (("CGameRules::CanDoThing",), (base, "exact")),
            (("CGameRules::can_do_thing.Evaluate", False), (base, "exact")),
            (("CPlanet::UpdateSomething",), (base, "engine")),
            (("mystery.unknown_thing.potential",), (None, "none")),
            # a key the game cut short matches by what is left
            (("decision.decision_very_long_very_lo", True, True), (base, "prefix")),
        ]
        for args, expected in cases:
            with self.subTest(name=args[0]):
                self.assertEqual(self.owner(*args), expected)

    def test_on_action_is_charged_to_its_last_hooker_instead_of_the_base_game(self):
        attribution = attribute(classify("on_monthly_pulse", root=True), self.index)
        self.assertEqual(attribution.owner.name, "Stellaris (base game)")
        self.assertEqual([mod.name for mod in attribution.others], ["Alpha", "Beta"])
        self.assertTrue(attribution.merged)

    def test_override_is_charged_to_the_first_definer(self):
        attribution = attribute(classify("is_contested", root=False), self.index)
        self.assertEqual((attribution.owner.name, [m.name for m in attribution.others]), ("Alpha", ["Beta"]))
        self.assertFalse(attribution.merged)

    def test_interleaved_definers_are_charged_to_the_last_definition_read(self):
        # Ethics and Civics Classic defines bio.1075 in events/000_... and in events/Z_..., around the base game's
        # events/biogenesis_... file: the game reads Z_ last and keeps that mod's event, not the base game's.
        base, mod = Mod("Stellaris (base game)", "game", None, -1), Mod("Ethics and Civics Classic", "ecc", "1100284147", 6)
        definitions = [Definition(mod, "events/000_fixes.txt", 10), Definition(base, "events/biogenesis_origin_events.txt", 1468),
                       Definition(mod, "events/Z_EaC_origin_events_biogenesis.txt", 4)]
        attribution = _owned(definitions, "exact", "event", merged=False)
        self.assertEqual((attribution.owner.name, [m.name for m in attribution.others]),
                         ("Ethics and Civics Classic", ["Stellaris (base game)"]))


if __name__ == "__main__":
    unittest.main()
