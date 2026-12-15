from concurrent.futures import ThreadPoolExecutor
import json
import os
import random
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parent.parent
BINARY = (ROOT / os.environ.get("COMMENT_TREE_BIN", "build/comment-tree")).resolve()


class CommentTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.db = Path(self.directory.name) / "comments.tsv"

    def run_cli(self, *args, code=0):
        result = subprocess.run(
            [BINARY, "--db", self.db, "--json", *args],
            capture_output=True, encoding="utf-8", timeout=10,
        )
        self.assertEqual(result.returncode, code, result.stdout + result.stderr)
        return json.loads(result.stdout)

    def test_forest_depth_and_preorder(self):
        root = self.run_cli("add", "小周", "看到了")["id"]
        other = self.run_cli("add", "小何", "另一楼")["id"]
        reply = self.run_cli("reply", str(root), "小何", "一级回复")["id"]
        last = self.run_cli("reply", str(reply), "小周", "二级回复")["id"]
        self.run_cli("reply", str(last), "小何", "第四层被拒", code=3)
        self.assertEqual(
            [(row["id"], row["parent"], row["depth"]) for row in self.run_cli("list")["comments"]],
            [(root, 0, 1), (reply, root, 2), (last, reply, 3), (other, 0, 1)],
        )
        self.assertEqual([r["id"] for r in self.run_cli("thread", str(reply))["comments"]], [reply, last])
        self.assertEqual(self.run_cli("stats"), dict(total=4, roots=2, replies=2, average=1,
                                                     depth=3, likes=0, maxDepth=3))

    def test_cascade_detaches_only_selected_subtree(self):
        for args in [("add", "A", "root"), ("reply", "1", "B", "remove"),
                     ("reply", "2", "C", "child"), ("reply", "1", "D", "keep"),
                     ("add", "E", "another root")]:
            self.run_cli(*args)
        self.run_cli("like", "3")
        self.assertEqual(self.run_cli("delete", "2"), {"removed": 2})
        for id_text in ("2", "3"):
            self.run_cli("find", id_text, code=2)
        self.assertEqual(self.run_cli("find", "1")["replies"], 1)
        self.assertEqual(self.run_cli("stats")["likes"], 0)
        self.assertEqual(self.run_cli("reply", "1", "F", "after deletion")["id"], 6)
        self.assertEqual(self.run_cli("delete", "1")["removed"], 3)
        self.assertEqual([r["id"] for r in self.run_cli("list")["comments"]], [5])
        self.run_cli("delete", "5")
        self.assertEqual(self.run_cli("stats")["average"], 0)
        self.assertEqual(self.run_cli("add", "G", "new root")["id"], 7)

    def test_sort_applies_to_siblings_and_does_not_change_storage(self):
        self.run_cli("seed")
        before = self.db.read_bytes()
        hot = [r["id"] for r in self.run_cli("list", "hot")["comments"]]
        newest = [r["id"] for r in self.run_cli("list", "new")["comments"]]
        old = [r["id"] for r in self.run_cli("list", "old")["comments"]]
        self.assertEqual(old, list(range(1, 10)))
        self.assertEqual(hot, [1, 2, 3, 4, 5, 6, 7, 8, 9])
        self.assertEqual(newest, [9, 7, 8, 5, 6, 1, 4, 2, 3])
        self.assertEqual(self.db.read_bytes(), before)
        self.run_cli("seed", code=1)
        self.assertEqual(self.db.read_bytes(), before)

    def test_utf8_limits_lookup_and_json_escaping(self):
        value = r'引号 " 与反斜线 \\'
        self.run_cli("add", "甲😀", value)
        self.run_cli("reply", "1", "甲", "江边")
        self.assertEqual(self.run_cli("find", "1")["text"], value)
        self.assertEqual([n["id"] for n in self.run_cli("author", "甲")["comments"]], [2])
        self.assertEqual([n["id"] for n in self.run_cli("search", "反斜线")["comments"]], [1])
        self.assertEqual(self.run_cli("search", "没有")["comments"], [])
        self.run_cli("add", "😀" * 32, "鸽" * 400)
        for author, body in [("😀" * 33, "x"), ("甲", "鸽" * 401), ("甲", " \t"), ("甲", "两\n行")]:
            self.run_cli("add", author, body, code=1)
        self.assertEqual(self.run_cli("stats")["total"], 3)

    def test_corrupt_save_stays_on_disk_and_is_not_replaced(self):
        for text in (
            b"DRIFT\n",
            b"COMMENT-TREE\t1\t3\n2\t1\t0\t0\tuser\tx\n",
            b"COMMENT-TREE\t1\t3\n1\t0\t0\t0\tuser\tx\n1\t0\t0\t0\tuser\ty\n",
            b"COMMENT-TREE\t1\t2\n1\t0\t0\t0\tuser\t\xff\n",
            b"COMMENT-TREE\t1\t2\n1\t0\t0\t0\tuser\tx",
        ):
            self.db.write_bytes(text)
            self.run_cli("add", "A", "refuse", code=5)
            self.assertEqual(self.db.read_bytes(), text)

    def test_concurrent_commands_share_one_snapshot(self):
        self.run_cli("add", "root", "join")
        with ThreadPoolExecutor(max_workers=8) as pool:
            ids = list(pool.map(
                lambda i: self.run_cli("reply", "1", "u", str(i))["id"], range(48)))
            list(pool.map(lambda _: self.run_cli("like", "1"), range(24)))
        self.assertEqual(sorted(ids), list(range(2, 50)))
        self.assertEqual(self.run_cli("find", "1")["likes"], 24)
        self.assertEqual(self.run_cli("find", "1")["replies"], 48)

    def test_legacy_migration_and_nested_trash_restore(self):
        self.db.write_text(
            "COMMENT-TREE\t1\t5\n"
            "1\t0\t43\t2\t甲\t楼主\n"
            "2\t1\t44\t3\t乙\t回复\n"
            "3\t2\t45\t5\t丙\t子回复\n"
            "4\t1\t46\t7\t丁\t另一支\n",
            encoding="utf-8",
        )
        self.assertEqual(self.run_cli("find", "1")["replies"], 3)
        self.assertTrue(self.db.read_text().startswith("COMMENT-TREE\t1\t"))
        self.assertEqual(self.run_cli("delete", "2"), {"removed": 2})
        self.assertTrue(self.db.read_text().startswith("COMMENT-TREE\t2\t"))
        self.assertEqual(self.run_cli("delete", "1"), {"removed": 2})
        self.assertEqual(self.run_cli("stats")["likes"], 0)
        trash = {item["comment"]["id"]: item for item in self.run_cli("trash")["items"]}
        self.assertTrue(trash[1]["canRestore"])
        self.assertFalse(trash[2]["canRestore"])
        before = self.db.read_bytes()
        self.run_cli("restore", "2", code=7)
        self.assertEqual(self.db.read_bytes(), before)
        self.assertEqual(self.run_cli("restore", "1"), {"restored": 2})
        self.assertEqual(self.run_cli("restore", "2"), {"restored": 2})
        self.assertEqual(self.run_cli("stats")["likes"], 17)
        self.assertEqual(self.run_cli("find", "1")["replies"], 3)
        self.assertEqual([row["id"] for row in self.run_cli("list")["comments"]], [1, 2, 3, 4])
        self.assertEqual(self.run_cli("trash")["items"], [])
        self.assertEqual(self.run_cli("reply", "1", "戊", "原编号不回收")["id"], 5)

    def test_pin_persists_and_stale_unpin_is_rejected(self):
        self.run_cli("seed")
        self.run_cli("pin", "3", code=1)
        self.assertEqual(self.run_cli("pin", "9"), {"pinned": 9})
        for order in ("hot", "new", "old"):
            view = self.run_cli("list", order)
            self.assertEqual((view["pinned"], view["comments"][0]["id"]), (9, 9))
        self.run_cli("pin", "7")
        self.run_cli("unpin", "9", code=8)
        self.assertEqual(self.run_cli("list")["pinned"], 7)
        self.assertEqual(self.run_cli("delete", "7")["removed"], 2)
        self.run_cli("restore", "7")
        self.assertEqual(self.run_cli("list")["pinned"], 0)

    def test_randomized_forest_matches_reference_model(self):
        rng = random.Random(461)
        records = {}
        marked = set()

        def chain(node):
            while node:
                yield node
                node = records[node]["parent"]

        for step in range(100):
            live = [i for i in records if not marked.intersection(chain(i))]
            choices = ["add"]
            if live:
                choices += ["remove", "like"]
            if marked:
                choices.append("restore")
            operation = rng.choice(choices)
            if operation == "add":
                parents = [i for i in live if records[i]["depth"] < 3]
                parent = rng.choice([0, *parents])
                args = ["reply", str(parent)] if parent else ["add"]
                id = self.run_cli(*args, "u", str(step))["id"]
                records[id] = {"parent": parent, "likes": 0,
                               "depth": 1 + (records[parent]["depth"] if parent else 0)}
            elif operation == "remove":
                id = rng.choice(live)
                count = sum(id in chain(i) for i in live)
                self.assertEqual(self.run_cli("delete", str(id))["removed"], count)
                marked.add(id)
            elif operation == "like":
                id = rng.choice(live)
                records[id]["likes"] += 1
                self.assertEqual(self.run_cli("like", str(id))["likes"], records[id]["likes"])
            else:
                id = rng.choice(sorted(marked))
                blocked = marked.intersection(chain(records[id]["parent"]))
                if blocked:
                    self.run_cli("restore", str(id), code=7)
                else:
                    self.run_cli("restore", str(id))
                    marked.remove(id)

            if step % 5 == 0:
                view = self.run_cli("list")
                expected = {i: records[i] for i in records if not marked.intersection(chain(i))}
                self.assertEqual({n["id"]: {k: n[k] for k in ("parent", "likes", "depth")}
                                  for n in view["comments"]}, expected)
                self.assertEqual(view["stats"]["likes"], sum(n["likes"] for n in expected.values()))
                self.assertEqual({entry["comment"]["id"] for entry in self.run_cli("trash")["items"]}, marked)

    def test_numbered_menu_persists_and_confirms_deletion(self):
        script = "1\n小王\n第一条\n2\n1\n小孙\n回复\n5\n1\nN\n7\n0\n"
        run = subprocess.run([BINARY, "--db", self.db], input=script, text=True,
                             capture_output=True, check=True, timeout=5)
        self.assertIn("评论 2  主评论 1  回复 1", run.stdout)
        self.assertEqual(self.run_cli("find", "2")["parent"], 1)


if __name__ == "__main__":
    unittest.main()
