from manga_manager_ai.core.chronology import LISTS
from manga_manager_ai.core.planner import group
from manga_manager_ai.core.scanner import scan
from test_build import Library


class Chronology(Library):
    def test_orders_and_editions(self):
        series = LISTS[0]
        for i, release in enumerate(reversed(series.releases)):
            self.add(f"[{series.author}] {release.titles[0]}", (i, 1, 1))
        self.add(f"[{series.author}] {series.releases[-1].titles[0]}_EN", "pink")
        self.add(f"[{series.aliases[0]}] {series.releases[0].titles[1]}", "green")
        self.add(f"[{series.author}] Unrelated")
        self.add(f"[Other] {series.releases[0].titles[0]}")
        groups = group(scan([self.lib]).items, {})
        self.assertEqual(len(groups), 3)
        s = next(s for s in groups if s.title == series.name)
        self.assertEqual([len(x.options) for x in s.slots], [2, 1, 1, 1, 1, 2])
        self.assertIn("Wagaya", s.slots[3].sample.path)
        self.assertIn("Hanashi 2", s.slots[4].sample.path)
        self.assertEqual(len(s.errors), 2)

    def test_custom(self):
        self.add("[Team] Rain")
        self.add("[Team] Sun", "blue")
        self.add("[Team] Cloud", "green")
        items = scan([self.lib]).items
        story = {"title": "Sky", "author": "Team", "entries": [[i.uid, i.digest] for i in reversed(items[1:])]}
        self.store.decide("story", "new", story)
        self.reopen()
        s = next(x for x in group(items, self.store.decisions()) if x.sid == "new")
        self.assertEqual([it.uid for it in s.selected], [items[2].uid, items[1].uid])
        self.assertFalse(s.errors)
        self.store.decide("story", "new", None)
        self.assertEqual(len(group(items, self.store.decisions())), 3)
