# 模拟抖音评论系统

短视频下的一条评论可以引出几轮对话。这个课程项目用 C11 多叉树保存回复关系，提供终端菜单和本地浏览器页面。可以切换讨论主题、将一条主评论置顶，也可以把整支回复移入回收站，再恢复到原来的楼层。

## 跑起来

需要 macOS 或 Linux、C11 编译器、Make 和 Python 3。C 程序可单独运行，浏览器服务使用 Python 标准库。

```sh
make demo DB=build/demo.tsv
make web DB=build/demo.tsv
```

打开终端给出的地址，默认是 `http://127.0.0.1:8787`。左侧可切换骑行、图书馆、校队三个主题。每个主题的评论、点赞、置顶和回收站独立保存。`make demo` 只为缺少存档的主题生成示例。去掉 `make demo`，换一个新的 `DB`，即可从空讨论开始。

也可用终端编号菜单打开同一份存档：

```sh
./build/comment-tree --db build/demo.tsv
./build/comment-tree --db build/demo.library.tsv
```

## 一条分支的来回

1. 打开骑行主题，搜索 `#3`。结果会显示这一条回复，并把它的两级上文标出来。
2. 给任意主评论点「置顶」，再切换热门、最新和原顺序。置顶楼在前，其余帖子和各楼回复仍按所选方式排列。
3. 将 `#2` 移入回收站。它和下面的 `#3` 会一起离开当前讨论，其他回复保留。切到回收站恢复 `#2`，两条评论会带着原编号和点赞返回。
4. 分别删除子回复和它的上级时，先恢复上级，再恢复单独移除的子回复。回收站会标出暂时无法恢复的分支。

终端也支持相同操作：

```sh
./build/comment-tree --db build/demo.tsv list hot
./build/comment-tree --db build/demo.tsv thread 1
./build/comment-tree --db build/demo.tsv author 鹭江骑车记
./build/comment-tree --db build/demo.tsv pin 1
./build/comment-tree --db build/demo.tsv delete 2
./build/comment-tree --db build/demo.tsv trash
./build/comment-tree --db build/demo.tsv restore 2
```

`--json` 可让命令输出结构化数据。`sh examples/walkthrough.sh` 会在独立的临时存档中演示，不改动现有数据。

## 存档和验证

旧版存档可直接读取。第一次写入时会自动保存成第 2 版，把置顶、原父编号和回收站记录写进同一个文件。新版存档需要本版程序打开。演示服务只绑定本机，点赞按点击次数统计。

`make test` 检查终端和 HTTP 接口，包括并发写入、旧版迁移、嵌套恢复、置顶冲突和主题隔离。命令级测试还用固定种子的操作序列，将程序结果同独立的父链模型逐步核对。

- [C 核心](src/comments.c)与[终端入口](src/main.c)
- [浏览器服务](server.py)与[页面](web/)
- [实现笔记](docs/实现笔记.md)
- [飞书课程原题](https://my.feishu.cn/docx/EeUJdgovfoOhdzxTxklcG1KInse)
