from http.client import HTTPConnection
import json
from pathlib import Path
from threading import Thread
import tempfile
import unittest

from server import CommentServer
from test_comments import BINARY


class WebTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.server = CommentServer(("127.0.0.1", 0), BINARY, Path(directory.name) / "test.tsv")
        thread = Thread(target=self.server.serve_forever, daemon=True)
        thread.start()

        def stop():
            self.server.shutdown()
            self.server.server_close()
            thread.join(3)

        self.addCleanup(stop)

    def send(self, method, path, data=None, headers=None):
        connection = HTTPConnection("127.0.0.1", self.server.server_address[1], timeout=5)
        try:
            headers = dict(headers or {})
            if data is not None:
                headers.setdefault("Content-Type", "application/json")
                data = json.dumps(data).encode()
            connection.request(method, path, data, headers)
            response = connection.getresponse()
            body = response.read().decode()
            if response.getheader("Content-Type").startswith("application/json"):
                body = json.loads(body)
            return response.status, body
        finally:
            connection.close()

    def test_static_page_and_persistent_nested_api(self):
        status, page = self.send("GET", "/")
        self.assertEqual(status, 200)
        self.assertIn("全部评论", page)
        self.assertEqual(self.send("GET", "/api/comments")[1]["stats"]["total"], 0)
        status, root = self.send("POST", "/api/comments", {"author": "阿七", "text": "新路"})
        self.assertEqual((status, root), (201, {"id": 1}))
        status, child = self.send("POST", "/api/comments", {"author": "六一", "text": "好走", "parent": 1})
        self.assertEqual((status, child), (201, {"id": 2}))
        self.assertEqual(self.send("POST", "/api/comments/2/like"), (200, {"likes": 1}))
        nodes = self.send("GET", "/api/comments?order=hot")[1]["comments"]
        self.assertEqual([(x["parent"], x["likes"]) for x in nodes], [(0, 0), (1, 1)])
        self.assertEqual(self.send("DELETE", "/api/comments/1"), (200, {"removed": 2}))
        self.assertEqual(self.send("GET", "/api/comments")[1]["comments"], [])

    def test_topics_isolate_same_ids_pin_and_trash(self):
        status, catalog = self.send("GET", "/api/topics")
        self.assertEqual(status, 200)
        self.assertEqual([topic["id"] for topic in catalog["topics"]], ["ride", "library", "club"])
        for topic in ("ride", "library"):
            self.assertEqual(self.send("POST", f"/api/comments?topic={topic}",
                                       {"author": topic, "text": "主评论"}), (201, {"id": 1}))
        self.assertEqual(self.send("POST", "/api/comments/1/pin?topic=library"), (200, {"pinned": 1}))
        self.assertEqual(self.send("GET", "/api/comments?topic=ride")[1]["pinned"], 0)
        self.assertEqual(self.send("DELETE", "/api/comments/1?topic=library"), (200, {"removed": 1}))
        self.assertEqual(self.send("GET", "/api/comments?topic=ride")[1]["stats"]["total"], 1)
        self.assertEqual(self.send("GET", "/api/trash?topic=ride")[1]["items"], [])
        self.assertEqual(self.send("GET", "/api/trash?topic=library")[1]["items"][0]["comment"]["author"], "library")
        self.assertEqual(self.send("POST", "/api/comments/1/restore?topic=library"), (200, {"restored": 1}))
        self.assertEqual(self.send("GET", "/api/trash?topic=library")[1]["items"], [])
        for topic in ("..%2Freadme", "", "ride&topic=club"):
            self.assertEqual(self.send("GET", f"/api/comments?topic={topic}")[0], 404)

    def test_api_rejects_invalid_params_and_cross_origin(self):
        self.assertEqual(self.send("POST", "/api/comments", {"author": "阿七", "text": ""})[0], 400)
        self.assertEqual(self.send("POST", "/api/comments", {"author": "阿七", "text": "x", "parent": True})[0], 400)
        self.assertEqual(self.send("GET", "/api/comments?order=no")[0], 400)
        self.assertEqual(self.send("POST", "/api/comments/3/like")[0], 404)
        self.assertEqual(self.send("POST", "/api/comments/3/like",
                                   headers={"Origin": "http://example.test"})[0], 403)
        self.assertEqual(self.send("GET", "/api/comments")[1]["comments"], [])
