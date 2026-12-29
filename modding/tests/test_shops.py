"""What shop entries sell (apmod_gui/shops.py, gamedata.py): no game files."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from apmod_gui.gamedata import BOOK, CLOTHES, FURNITURE, ITEM, sold_kind  # noqa: E402
from apmod_gui import pricing, unlocks  # noqa: E402
from apmod_gui.shops import Row, kinds_by_tab, rows_from_mod, rules_for_mirror, rules_from_rows, view_order  # noqa: E402


def entry(i, tab, unk):
    return {"id": i, "tab": tab, "unk": unk, "name": f"n{i}", "description": "", "price": 1, "lead": 0,
            "seasons": ["spring"], "conditions": [-1, 0] * 4 + [-1] * 4}


class Shops(unittest.TestCase):
    def test_kinds(self):
        rows = [Row(e, e) for e in (entry(1, 0, 263), entry(2, 1, 256), entry(3, 1, 0), entry(4, 1, 0), entry(5, 1, 262))]
        rows.append(Row(entry(6, 0, 0)))     # an item a mod put among the clothes doesn't count
        kinds = kinds_by_tab(rows)
        self.assertEqual(kinds[0], {CLOTHES: 263})
        self.assertEqual(kinds[1], {ITEM: 0, BOOK: 262})
        self.assertEqual(list(kinds[1])[0], ITEM)
        self.assertEqual(kinds_by_tab([]), {})

    def test_kind_of_an_added_entry_is_saved(self):
        base = [entry(1, 0, 259)]
        plain = Row(entry(9, 0, 259))
        copied = Row(entry(8, 0, 259), None, (1, 0))
        rules = rules_from_rows([Row(dict(base[0]), base[0]), plain, copied], base)
        self.assertEqual(rules["add"][0]["unk"], 259)
        self.assertNotIn("unk", rules["add"][1])
        doc = {"stock": base, "messages": []}
        self.assertEqual([sold_kind(r.entry) for r in rows_from_mod(doc, rules)], [FURNITURE] * 3)

    def test_unlocks(self):
        rules = {78: [[1, 116, -1, 4, 0, 1000], [0, 3913, -1, 0, 0, 1]],
                 79: [[1, 116, -1, 4, 0, 2000], [0, 78, -1, 0, 0, 1]], 102: [[1, 86, -1, 0, 0, 1]]}
        a, b, c = entry(1, 0, 0), entry(2, 0, 0), entry(3, 0, 0)
        b["conditions"] = [980, 2, -1, 0, -1, 0, -1, 0, 79, -1, -1, -1]
        c["conditions"] = unlocks.with_flags(b["conditions"], (78,))
        self.assertEqual(c["conditions"], [980, 2, -1, 0, -1, 0, -1, 0, 78, -1, -1, -1])
        self.assertEqual(unlocks.materials_of(b), [(980, 2)])
        self.assertEqual([unlocks.short(unlocks.flags_of(e), rules) for e in (a, b, c)], ["From the start", "Level 3", "Level 2"])
        self.assertEqual(unlocks.full((79,), rules), "Level 3: 2,000 G of anything shipped")
        self.assertEqual(unlocks.full((78,), rules), "Level 2: 1,000 G of anything shipped and a story event")
        self.assertEqual(unlocks.short((102,), rules), "Barn Lv. 2")
        self.assertEqual(unlocks.short((79,), {}), "Level 3")      # (no table: still a level)
        self.assertEqual(unlocks.choices([a, b, c]), [(), (78,), (79,)])
        rows = [Row(a, a), Row(b, b), Row(c)]
        self.assertEqual(view_order(rows), [0, 1, 2])
        self.assertEqual(view_order(rows, 5), [0, 2, 1])
        self.assertEqual(view_order(rows, 6)[0], 2)

    def test_changed_unlock_is_saved(self):
        base = [entry(1, 0, 0), entry(2, 0, 0)]
        base[1]["conditions"] = unlocks.with_flags(base[1]["conditions"], (78,))
        moved, added = Row(dict(base[0]), base[0]), Row(entry(9, 0, 0), None, (2, 0))
        moved.entry["conditions"] = added.entry["conditions"] = unlocks.with_flags(base[0]["conditions"], (79,))
        rules = rules_from_rows([moved, Row(dict(base[1]), base[1]), added], base)
        rows = rows_from_mod({"stock": base, "messages": []}, rules)
        self.assertEqual([unlocks.flags_of(r.entry) for r in rows], [(79,), (78,), (79,)])

    def test_phone_prices_are_double(self):
        base = [entry(1, 0, 0), entry(2, 0, 0)]
        phone = [dict(e, price=2 * e["price"]) for e in base]
        dearer, added = Row(dict(base[0], price=30), base[0]), Row(dict(entry(9, 0, 0), price=440), None, (2, 0))
        rows = [dearer, Row(dict(base[1]), base[1]), added]
        rules = rules_for_mirror(rows, phone)
        self.assertEqual(rules["edit"][0]["set"], {"price": 60})
        self.assertEqual(rules["add"][0]["price"], 880)
        self.assertEqual((dearer.entry["price"], added.entry["price"]), (30, 440))

    def test_suggested_prices(self):
        self.assertEqual([pricing.price(540, f) for f in (2.0, 1.2, 0.8)], [1080, 650, 440])
        self.assertEqual(pricing.price(515, 0.8), 420)          # 412, rounded up
        self.assertEqual(pricing.price(50, 1.2), 60)            # (exact: not 70)
        self.assertEqual(pricing.price(733, 2.0, 2), 2940)      # by phone: the rounded price twice
        ships = (300, 733, 240, 95, 510)
        for f, _ in pricing.RULES:
            for phone in (1, 2):
                rule = pricing.tab_rule([(s, pricing.price(s, f, phone)) for s in ships])
                self.assertEqual((rule[0], rule[2]), (f, phone))
        self.assertIsNone(pricing.tab_rule([(450, 200), (675, 300), (1000, 400)]))
        self.assertIsNone(pricing.tab_rule([(300, 600)]))       # too few to tell
        self.assertIsNone(pricing.tab_rule([(0, 111)] * 5))


if __name__ == "__main__":
    unittest.main()
