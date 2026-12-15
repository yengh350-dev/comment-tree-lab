#!/usr/bin/env python3
"""Loopback adapter. Every mutation is executed and saved by the C program."""

import argparse
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import re
import subprocess
from urllib.parse import parse_qs, urlsplit

ROOT = Path(__file__).resolve().parent
ASSETS = {
    "/": ("index.html", "text/html; charset=utf-8"),
    "/app.js": ("app.js", "text/javascript; charset=utf-8"),
    "/style.css": ("style.css", "text/css; charset=utf-8"),
}
COMMENT_ROUTE = re.compile(r"/api/comments/([1-9][0-9]{0,9})(?:/(like|pin|unpin|restore))?")
MAX_BODY = 8192
ERROR_STATUS = {1: 400, 2: 404, 3: 409, 4: 503, 5: 500, 6: 500, 7: 409, 8: 409}
TOPICS = {
    "ride": {
        "title": "江边周末骑行",
        "summary": "南岸线路、看江的位置和回程的路。",
        "stops": ["南岸入口", "红色慢行道", "轮渡码头"],
    },
    "library": {
        "title": "图书馆延时开放",
        "summary": "各楼层闭馆时间、座位和晚间离馆路线。",
        "stops": ["大厅", "三楼自习区", "西侧门"],
    },
    "club": {
        "title": "校队周末训练",
        "summary": "周六集合时间、热身安排和器材分工。",
        "stops": ["器材室", "东操场", "边线集合"],
    },
}


def topic_database(path, topic):
    return path if topic == "ride" else path.with_name(f"{path.stem}.{topic}{path.suffix}")


def seed_topics(binary, base):
    for topic, metadata in TOPICS.items():
        path = topic_database(base, topic)
        if path.exists() or path.is_symlink():
            print(f"已有存档，保留内容：{path}")
            continue
        result = subprocess.run([binary, "--db", path, "seed", topic], check=False)
        if result.returncode:
            return result.returncode
        print(f"{metadata['title']} → {path}", flush=True)
    return 0


class RequestError(Exception):
    def __init__(self, status, reason):
        self.status = status
        self.reason = reason


class CommentServer(ThreadingHTTPServer):
    def __init__(self, address, binary, database):
        self.binary = binary
        self.database = database
        super().__init__(address, CommentHandler)


class CommentHandler(BaseHTTPRequestHandler):
    def setup(self):
        super().setup()
        self.connection.settimeout(10)

    def respond(self, status, payload, mime):
        self.send_response(status)
        self.send_header("Content-Type", mime)
        self.send_header("Content-Length", str(len(payload)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Content-Security-Policy",
                         "default-src 'self'; base-uri 'none'; frame-ancestors 'none'; form-action 'self'")
        self.end_headers()
        self.wfile.write(payload)

    def send_json(self, status, payload):
        self.respond(status, json.dumps(payload, ensure_ascii=False).encode("utf-8"),
                     "application/json; charset=utf-8")

    def engine(self, topic, *args):
        try:
            result = subprocess.run(
                [self.server.binary, "--json", "--db", topic_database(self.server.database, topic), *args],
                capture_output=True, encoding="utf-8", timeout=8, check=False,
            )
            payload = json.loads(result.stdout)
        except subprocess.TimeoutExpired as err:
            raise RequestError(503, "存档正忙，请稍后重试。") from err
        except (OSError, ValueError, UnicodeError) as err:
            raise RequestError(500, "无法读取评论程序的结果。") from err
        if result.returncode:
            raise RequestError(ERROR_STATUS.get(result.returncode, 500),
                               payload.get("error", "评论操作失败。"))
        return payload

    def read_fields(self):
        if self.headers.get_content_type() != "application/json":
            raise RequestError(415, "请求正文须为 JSON。")
        size = self.headers.get("Content-Length", "")
        if not size.isdecimal() or len(size) > 5 or not 1 <= int(size) <= MAX_BODY:
            raise RequestError(413, "请求正文为空或过长。")
        try:
            item = json.loads(self.rfile.read(int(size)).decode("utf-8"))
        except (ValueError, OSError, RecursionError) as err:
            raise RequestError(400, "无法解析输入。") from err
        if not isinstance(item, dict):
            raise RequestError(400, "请求须包含作者和正文。")
        author, body = item.get("author"), item.get("text")
        parent = item.get("parent", 0)
        if (not isinstance(author, str) or not isinstance(body, str)
                or type(parent) is not int or not 0 <= parent < 2**32 - 1):
            raise RequestError(400, "作者、正文或父评论编号格式有误。")
        try:
            for value, limit in ((author, 32), (body, 400)):
                value.encode("utf-8")
                if not 1 <= len(value.strip()) <= limit or "\0" in value:
                    raise ValueError("invalid field")
        except ValueError as err:
            raise RequestError(400, "作者限 32 字，正文限 400 字，且均不能为空。") from err
        return author.strip(), body.strip(), parent

    def dispatch(self, method):
        try:
            port = self.server.server_address[1]
            valid_hosts = {f"127.0.0.1:{port}", f"localhost:{port}"}
            if port == 80:
                valid_hosts.update(("127.0.0.1", "localhost"))
            host = self.headers.get("Host", "")
            origin = self.headers.get("Origin")
            if host not in valid_hosts or (origin and origin != f"http://{host}"):
                raise RequestError(403, "此演示只接受当前本地地址的请求。")
            target = urlsplit(self.path)
            if method == "GET" and target.path in ASSETS:
                name, mime = ASSETS[target.path]
                self.respond(HTTPStatus.OK, (ROOT / "web" / name).read_bytes(), mime)
                return
            if method == "GET" and target.path == "/api/topics":
                self.send_json(200, {"topics": [{"id": key, **value} for key, value in TOPICS.items()]})
                return
            params = parse_qs(target.query, keep_blank_values=True)
            selected = params.get("topic", ["ride"])
            if len(selected) != 1 or selected[0] not in TOPICS:
                raise RequestError(404, "找不到该讨论主题。")
            topic = selected[0]
            if target.path == "/api/trash" and method == "GET":
                self.send_json(200, self.engine(topic, "trash"))
                return
            if target.path == "/api/comments":
                if method == "GET":
                    order = params.get("order", ["hot"])[0]
                    if order not in {"hot", "new", "old"}:
                        raise RequestError(400, "未知排序方式。")
                    self.send_json(200, self.engine(topic, "list", order))
                    return
                if method == "POST":
                    author, body, parent = self.read_fields()
                    args = ("reply", str(parent), author, body) if parent else ("add", author, body)
                    self.send_json(201, self.engine(topic, *args))
                    return
            match = COMMENT_ROUTE.fullmatch(target.path)
            if match:
                id_text, suffix = match.groups()
                if method == "POST" and suffix:
                    self.send_json(200, self.engine(topic, suffix, id_text))
                    return
                if method == "DELETE" and not suffix:
                    self.send_json(200, self.engine(topic, "delete", id_text))
                    return
            raise RequestError(404, "找不到该页面或操作。")
        except RequestError as err:
            self.send_json(err.status, {"error": err.reason})

    def do_GET(self):
        self.dispatch("GET")

    def do_POST(self):
        self.dispatch("POST")

    def do_DELETE(self):
        self.dispatch("DELETE")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=ROOT / "build/comment-tree")
    parser.add_argument("--db", type=Path, default=Path("comments.tsv"))
    parser.add_argument("--port", type=int, default=8787)
    parser.add_argument("--seed", action="store_true", help="为没有存档的主题载入示例后退出")
    args = parser.parse_args()
    if not args.binary.is_file():
        parser.error("找不到 C 程序，请先运行 make。")
    if not args.db.parent.is_dir():
        parser.error("存档的上级目录不存在。")
    if args.seed:
        return seed_topics(args.binary.resolve(), args.db.absolute())
    with CommentServer(("127.0.0.1", args.port), args.binary.resolve(), args.db.absolute()) as server:
        print(f"http://127.0.0.1:{server.server_address[1]}", flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    raise SystemExit(main())
