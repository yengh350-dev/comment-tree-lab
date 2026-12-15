# 模拟抖音评论系统

短视频下的一条评论可能接着几轮对话。这个课程项目把回复关系保存成多叉树，用 C11 实现评论操作，同时提供终端菜单和一个本地浏览器页面。两种入口读写同一份存档。

## 跑起来

需要 macOS 或 Linux、C11 编译器、Make 和 Python 3。C 端可单独运行。浏览器页面及测试只用 Python 标准库。

```sh
make
make demo DB=build/demo.tsv
make web DB=build/demo.tsv
```

打开终端给出的地址，默认是 `http://127.0.0.1:8787`。示例讨论有 4 条主评论、5 条回复，可直接试排序、回帖和删除。用于演示的文件已存在时，`demo` 会保留原内容。想从空讨论开始，可以给 `DB` 指定一个新的文件名。

同一份数据也可用编号菜单打开：

```sh
./build/comment-tree --db build/demo.tsv
```

## 试三件事

1. 按热门查看点赞顺序，再切到最新。每组兄弟评论独立排序，回复一直留在自己的父评论下面。
2. 搜索 `#3`。结果会带上这条回复的两级上文。尝试继续回复这一层时，界面会标明已达上限。
3. 删除 `#2`，确认框会显示它和子回复一共会删多少条。重新打开程序可以核对存档和统计。

浏览器搜索支持正文、昵称子串及 `#编号`。终端可按 ID、作者全名和正文关键词分别查询：

```sh
./build/comment-tree --db build/demo.tsv list hot
./build/comment-tree --db build/demo.tsv thread 1
./build/comment-tree --db build/demo.tsv author 鹭江骑车记
./build/comment-tree --db build/demo.tsv search 轮渡
./build/comment-tree --db build/demo.tsv --json stats
```

## 代码从哪里读

| 文件 | 内容 |
| --- | --- |
| [src/comments.c](src/comments.c) | 评论树、ID 索引、递归遍历、排序和存档 |
| [src/main.c](src/main.c) | 编号菜单、命令参数、命令级文件锁及 JSON 输出 |
| [server.py](server.py) | 本地 HTTP 入口，把浏览器请求交给 C 程序处理 |
| [web/](web/) | 评论列表、展开回复、搜索、排序和发布表单 |
| [docs/实现笔记.md](docs/实现笔记.md) | 数据结构、复杂度、存档格式和验收路径 |

运行 `make test` 会重新检查终端和 HTTP 接口，包括并发写入、删除后重载、坏存档保护和三级深度限制。演示服务只绑定本机。点赞是课堂用计数，每次操作加一；删除作用于当前演示存档。

[飞书课程原题](https://my.feishu.cn/docx/EeUJdgovfoOhdzxTxklcG1KInse)
