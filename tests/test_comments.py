from concurrent.futures import ThreadPoolExecutor
import json
import os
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

    def test_numbered_menu_persists_and_confirms_deletion(self):
        script = "1\n小王\n第一条\n2\n1\n小孙\n回复\n5\n1\nN\n7\n0\n"
        run = subprocess.run([BINARY, "--db", self.db], input=script, text=True,
                             capture_output=True, check=True, timeout=5)
        self.assertIn("评论 2  主评论 1  回复 1", run.stdout)
        self.assertEqual(self.run_cli("find", "2")["parent"], 1)


if __name__ == "__main__":
    unittest.main()
