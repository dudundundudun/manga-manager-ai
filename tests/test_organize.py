from manga_manager_ai.core.scanner import scan, Cancelled
from manga_manager_ai.core.planner import group
from manga_manager_ai.core.organize import organize, Entry
from test_build import Library, snapshot


class Organize(Library):
    def run_copy(self, entries, **kwargs):
        return organize(entries, [self.lib], self.out, self.path.parent, **kwargs)

    def test_multiple_works(self):
        for name in ("Иван/Лес Ch. 1", "Иван/Лес Ch. 2", "Иван/Река Ch. 1", "Иван/Луна/01"):
            self.add(name)
        before = snapshot(self.lib)
        items = scan([self.lib]).items
        series = group(items, {})
        self.assertEqual(len(series), 3)
        self.assertEqual({s.author for s in series}, {"Иван"})
        entries = [Entry(it, it.author) for it in items]
        copied, skipped = self.run_copy(entries)
        self.assertEqual((len(copied), len(skipped)), (4, 0))
        for it in items:
            self.assertTrue((self.out / "Иван" / it.title).is_dir())
        self.assertEqual(before, snapshot(self.lib))
        old = snapshot(self.out)
        self.assertEqual(len(self.run_copy(entries)[1]), 4)
        self.assertEqual(old, snapshot(self.out))

    def test_translators(self):
        self.add("[ABC] Sun Ch. 1 =Moon Team=")
        self.add("[ABC] Sun Ch. 2 [Перевод - Роса]")
        folder = self.add("[DEF] Rain Ch. 1")
        (folder / "ComicInfo.xml").write_text("<ComicInfo><Translator>Moon Team</Translator></ComicInfo>")
        items = scan([self.lib]).items
        self.assertEqual({it.translator for it in items}, {"Moon Team", "Роса"})
        self.assertEqual(len(self.run_copy([Entry(i, i.translator) for i in items])[0]), 3)
        self.assertTrue((self.out / "Роса/Sun").is_dir())
        self.assertTrue((self.out / "Moon Team/Rain").is_dir())
        self.assertTrue((self.out / "Moon Team/Sun").is_dir())

    def test_collision_and_cancel(self):
        self.add("Sea/01")
        self.add("Sea/02")
        a, b = scan([self.lib]).items
        with self.assertRaises(ValueError):
            self.run_copy([Entry(a, "..")])
        with self.assertRaises(ValueError):
            self.run_copy([Entry(a, "")])
        def stop():
            if any(self.out.glob(".mma-*")):
                raise Cancelled()
        with self.assertRaises(Cancelled):
            self.run_copy([Entry(a, "Team")], check=stop)
        self.assertFalse(list(self.out.iterdir()))
        self.assertEqual(len(self.run_copy([Entry(a, "../Team")])[0]), 1)
        self.assertFalse((self.out.parent / "Team").exists())
