#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "comments.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    const char *path;
    bool json;
} Options;

typedef struct {
    bool json, first;
    unsigned base_depth;
    size_t matches;
    const char *filter;
    bool by_author;
    uint32_t pinned;
} View;

static void json_string(const char *s)
{
    putchar('"');
    for (; *s; ++s) {
        unsigned char ch = (unsigned char)*s;
        if (ch == '"' || ch == '\\') {
            putchar('\\');
            putchar(ch);
        } else if (ch < 32) printf("\\u%04x", (unsigned)ch);
        else putchar(ch);
    }
    putchar('"');
}

static void node_json(const Comment *node)
{
    printf("{\"id\":%" PRIu32 ",\"parent\":%" PRIu32 ",\"depth\":%u,\"created\":%" PRIu64
           ",\"likes\":%" PRIu32 ",\"replies\":%zu,\"author\":",
           node->id, node->parent ? node->parent->id : 0, node->depth, node->created,
           node->likes, node->replies);
    json_string(node->author);
    fputs(",\"text\":", stdout);
    json_string(node->text);
    putchar('}');
}

static bool show_node(const Comment *node, void *data)
{
    View *view = data;
    if (view->filter) {
        bool match = view->by_author ? strcmp(node->author, view->filter) == 0
                                    : strstr(node->text, view->filter) != NULL;
        if (!match) return true;
    }
    ++view->matches;
    if (view->json) {
        if (!view->first) putchar(',');
        node_json(node);
    } else {
        int indent = view->filter ? 0 : (int)(node->depth - view->base_depth) * 4;
        printf("%*s%s#%" PRIu32 "  %s  [赞 %" PRIu32 " · 回复 %zu]%s  %s\n", indent, "",
               indent ? "└─ " : "", node->id, node->author, node->likes, node->replies,
               node->id == view->pinned ? " [置顶]" : "", node->text);
    }
    view->first = false;
    return !ferror(stdout);
}

static void stats(const Comments *tree, bool json)
{
    size_t replies = tree->count - tree->roots.size;
    double average = tree->roots.size ? (double)replies / (double)tree->roots.size : 0.0;
    unsigned depth = MAX_DEPTH;
    while (depth && !tree->levels[depth - 1]) --depth;
    if (json)
        printf("{\"total\":%zu,\"roots\":%zu,\"replies\":%zu,\"average\":%.2f,"
               "\"depth\":%u,\"likes\":%" PRIu64 ",\"maxDepth\":%d}",
               tree->count, tree->roots.size, replies, average, depth, tree->likes, MAX_DEPTH);
    else
        printf("评论 %zu  主评论 %zu  回复 %zu  平均每楼 %.2f 条回复  最深 %u/%d 层  点赞 %" PRIu64 "\n",
               tree->count, tree->roots.size, replies, average, depth, MAX_DEPTH, tree->likes);
}

static bool id_argument(const char *arg, uint32_t *id)
{
    uint64_t value;
    if (!parse_u64(arg, &value) || !value || value >= UINT32_MAX) return false;
    *id = (uint32_t)value;
    return true;
}

static bool order_argument(const char *arg, Order *order)
{
    if (!strcmp(arg, "old")) *order = ORDER_OLD;
    else if (!strcmp(arg, "new")) *order = ORDER_NEW;
    else if (!strcmp(arg, "hot")) *order = ORDER_HOT;
    else return false;
    return true;
}

static Result show(const Comments *tree, const Comment *root, Order order,
                   const char *filter, bool by_author, bool json)
{
    View view = {.json = json, .first = true, .base_depth = root ? root->depth : 1,
                 .filter = filter, .by_author = by_author, .pinned = tree->pinned};
    if (json) fputs("{\"comments\":[", stdout);
    if (root && !show_node(root, &view)) return IO;
    bool ok = root ? comments_walk(&root->children, order, show_node, &view)
                   : comments_walk_roots(tree, order, show_node, &view);
    if (!ok) return UNAVAILABLE;
    if (json) {
        fputs("],\"stats\":", stdout);
        stats(tree, true);
        printf(",\"pinned\":%" PRIu32 "}\n", tree->pinned);
    } else if (!view.matches) puts("暂无符合条件的评论。");
    return OK;
}

static int compare_archived(const void *left, const void *right)
{
    const Comment *a = *(const Comment *const *)left, *b = *(const Comment *const *)right;
    if (a->archived_at != b->archived_at) return a->archived_at > b->archived_at ? -1 : 1;
    return (b->id > a->id) - (b->id < a->id);
}

static Result show_trash(const Comments *tree, bool json)
{
    size_t count = tree->trash.size;
    if (!count) {
        if (json) {
            fputs("{\"items\":[],\"stats\":", stdout);
            stats(tree, true);
            puts("}");
        } else puts("回收站为空。");
        return OK;
    }
    if (count > SIZE_MAX / sizeof(const Comment *)) return UNAVAILABLE;
    const Comment **nodes = malloc(count * sizeof *nodes);
    if (!nodes) return UNAVAILABLE;
    size_t i = 0;
    for (const Comment *node = tree->trash.first; node; node = node->next) nodes[i++] = node;
    qsort(nodes, count, sizeof *nodes, compare_archived);
    if (json) fputs("{\"items\":[", stdout);
    for (i = 0; i < count; ++i) {
        const Comment *node = nodes[i];
        bool can_restore = !node->parent || comments_find(tree, node->parent->id);
        if (json) {
            if (i) putchar(',');
            printf("{\"archivedAt\":%" PRIu64 ",\"canRestore\":%s,\"comment\":",
                   node->archived_at, can_restore ? "true" : "false");
            node_json(node);
            putchar('}');
        } else {
            printf("#%" PRIu32 "  %s  共 %zu 条  %s  %s\n", node->id, node->author, node->replies + 1,
                   can_restore ? "可恢复" : "请先恢复上级", node->text);
        }
    }
    if (json) {
        fputs("],\"stats\":", stdout);
        stats(tree, true);
        puts("}");
    }
    free(nodes);
    return OK;
}

static void usage(void)
{
    puts("用法: comment-tree [--db FILE | --memory] [--json] [命令 参数]\n"
         "不传命令进入编号菜单。默认存档为 comments.tsv。\n"
         "  add AUTHOR TEXT            添加主评论\n"
         "  reply ID AUTHOR TEXT       回复指定评论\n"
         "  list [old|new|hot]          显示全部评论\n"
         "  thread ID [old|new|hot]     显示该评论和整棵子树\n"
         "  find ID                    查看一条评论\n"
         "  author NAME                搜索同名作者\n"
         "  search TEXT                按正文搜索\n"
         "  like ID                    点赞\n"
         "  delete ID                  级联移入回收站\n"
         "  trash / restore ID         查看回收站 / 恢复分支\n"
         "  pin ID / unpin             置顶主评论 / 取消置顶\n"
         "  stats                      查看统计\n"
         "  seed [ride|library|club]   向全新存档写入示例");
}

static Result persist(const Comments *tree, const Options *opts)
{
    return opts->path ? comments_save(tree, opts->path) : OK;
}

static Result execute(Comments *tree, const Options *opts, int argc, char **argv)
{
    const char *command = argv[0];
    bool json = opts->json;
    uint32_t id, parent = 0, likes;
    size_t removed;
    Order order = ORDER_OLD;
    Result result;
    if (!strcmp(command, "list") && (argc == 1 || (argc == 2 && order_argument(argv[1], &order))))
        return show(tree, NULL, order, NULL, false, json);
    if ((!strcmp(command, "author") || !strcmp(command, "search")) && argc == 2 && *argv[1])
        return show(tree, NULL, order, argv[1], !strcmp(command, "author"), json);
    if (!strcmp(command, "stats") && argc == 1) {
        stats(tree, json);
        if (json) putchar('\n');
        return OK;
    }
    if ((!strcmp(command, "find") || !strcmp(command, "thread")) && argc >= 2 && id_argument(argv[1], &id)) {
        Comment *node = comments_find(tree, id);
        if (!node) return MISSING;
        if (!strcmp(command, "thread") && (argc == 2 || (argc == 3 && order_argument(argv[2], &order))))
            return show(tree, node, order, NULL, false, json);
        if (!strcmp(command, "find") && argc == 2) {
            View view = {.json = json, .first = true, .base_depth = node->depth};
            if (!show_node(node, &view)) return IO;
            if (json) putchar('\n');
            return OK;
        }
        return INVALID;
    }
    if ((!strcmp(command, "add") && argc == 3) ||
        (!strcmp(command, "reply") && argc == 4 && id_argument(argv[1], &parent))) {
        result = comments_add(tree, parent, argv[argc - 2], argv[argc - 1], &id);
        if (result == OK) result = persist(tree, opts);
        if (result != OK) return result;
        if (json) printf("{\"id\":%" PRIu32 "}\n", id);
        else printf("已发布 #%" PRIu32 "\n", id);
        return OK;
    }
    if (!strcmp(command, "like") && argc == 2 && id_argument(argv[1], &id)) {
        result = comments_like(tree, id, &likes);
        if (result == OK) result = persist(tree, opts);
        if (result != OK) return result;
        if (json) printf("{\"likes\":%" PRIu32 "}\n", likes);
        else printf("#%" PRIu32 " 已获 %" PRIu32 " 个赞\n", id, likes);
        return OK;
    }
    if (!strcmp(command, "delete") && argc == 2 && id_argument(argv[1], &id)) {
        result = comments_delete(tree, id, &removed);
        if (result == OK) result = persist(tree, opts);
        if (result != OK) return result;
        if (json) printf("{\"removed\":%zu}\n", removed);
        else printf("已移入回收站 %zu 条评论（含子回复）。\n", removed);
        return OK;
    }
    if (!strcmp(command, "trash") && argc == 1) return show_trash(tree, json);
    if (!strcmp(command, "restore") && argc == 2 && id_argument(argv[1], &id)) {
        result = comments_restore(tree, id, &removed);
        if (result == OK) result = persist(tree, opts);
        if (result != OK) return result;
        if (json) printf("{\"restored\":%zu}\n", removed);
        else printf("已恢复 %zu 条评论。\n", removed);
        return OK;
    }
    if ((!strcmp(command, "pin") && argc == 2 && id_argument(argv[1], &id)) ||
        (!strcmp(command, "unpin") && (argc == 1 || (argc == 2 && id_argument(argv[1], &id))))) {
        if (!strcmp(command, "unpin")) {
            if (argc == 2 && tree->pinned != id) return PIN_CHANGED;
            id = 0;
        }
        result = comments_pin(tree, id);
        if (result == OK) result = persist(tree, opts);
        if (result != OK) return result;
        if (json) printf("{\"pinned\":%" PRIu32 "}\n", id);
        else if (id) printf("#%" PRIu32 " 已置顶。\n", id);
        else puts("已取消置顶。");
        return OK;
    }
    if (!strcmp(command, "seed") && (argc == 1 || argc == 2)) {
        result = comments_demo(tree, argc == 2 ? argv[1] : "ride");
        if (result == OK) result = persist(tree, opts);
        if (result != OK) return result;
        if (json) printf("{\"inserted\":%zu}\n", tree->count);
        else printf("已载入 %zu 条示例评论。\n", tree->count);
        return OK;
    }
    return INVALID;
}

static void report(Result error, bool json)
{
    static const char *messages[] = {
        "", "命令或字段无效。作者限 32 字，正文限 400 字；示例只能载入全新存档。",
        "找不到该评论。", "已到第 3 层，无法继续回复。", "存储空间、内存或计数已达上限。",
        "存档格式损坏，已停止读取。", "无法读写存档或输出。", "请先恢复上级评论，再恢复这条分支。", "置顶评论已变更，请刷新后重试。"
    };
    if (json) {
        printf("{\"code\":%d,\"error\":", error);
        json_string(messages[error]);
        puts("}");
    } else fprintf(stderr, "%s\n", messages[error]);
}

static bool prompt(const char *label, char *buffer, size_t capacity)
{
    fputs(label, stdout);
    fflush(stdout);
    if (!fgets(buffer, (int)capacity, stdin)) return false;
    char *newline = strchr(buffer, '\n');
    if (!newline && !feof(stdin)) {
        int c;
        while ((c = getchar()) != '\n' && c != EOF) {}
        fputs("输入太长，请重试。\n", stderr);
        return false;
    }
    buffer[strcspn(buffer, "\r\n")] = '\0';
    return true;
}

static Result run_command(const Options *opts, int argc, char **argv);

static bool menu(Comments *tree, const Options *opts)
{
    char choice[32], id[32], author[MAX_AUTHOR * 4 + 2], body[MAX_TEXT * 4 + 2];
    char *args[4];
    for (;;) {
        puts("\n1 发主评论   2 回复      3 显示评论   4 查找\n"
             "5 删除       6 点赞      7 统计       8 载入示例\n"
             "9 回收站     10 恢复     11 置顶      12 取消置顶\n0 退出");
        if (!prompt("选择> ", choice, sizeof choice)) {
            if (feof(stdin) || ferror(stdin)) return !ferror(stdin);
            continue;
        }
        int count = 1;
        if (!strcmp(choice, "0")) return true;
        if (!strcmp(choice, "1") || !strcmp(choice, "2")) {
            bool reply = !strcmp(choice, "2");
            args[0] = reply ? "reply" : "add";
            if (reply) {
                if (!prompt("父评论 ID> ", id, sizeof id)) continue;
                args[count++] = id;
            }
            if (!prompt("作者> ", author, sizeof author) || !prompt("正文> ", body, sizeof body)) continue;
            args[count++] = author;
            args[count++] = body;
        } else if (!strcmp(choice, "3")) {
            if (!prompt("排序 old / new / hot [old]> ", id, sizeof id)) continue;
            args[0] = "list";
            if (*id) args[count++] = id;
        } else if (!strcmp(choice, "4")) {
            if (!prompt("查找方式 1 ID / 2 作者 / 3 正文> ", choice, sizeof choice)) continue;
            const char *method = !strcmp(choice, "1") ? "find" : !strcmp(choice, "2") ? "author"
                                 : !strcmp(choice, "3") ? "search" : NULL;
            if (!method) { report(INVALID, false); continue; }
            if (!prompt("查找内容> ", body, sizeof body)) continue;
            args[0] = (char *)method;
            args[count++] = body;
        } else if (!strcmp(choice, "5") || !strcmp(choice, "6")) {
            bool deleting = !strcmp(choice, "5");
            if (!prompt("评论 ID> ", id, sizeof id)) continue;
            if (deleting) {
                uint32_t parsed;
                if (!id_argument(id, &parsed)) { report(INVALID, false); continue; }
                if (!prompt("将评论和全部回复移入回收站。确认 y / N> ", choice, sizeof choice) ||
                    strcmp(choice, "y")) continue;
            }
            args[0] = deleting ? "delete" : "like";
            args[count++] = id;
        } else if (!strcmp(choice, "7")) args[0] = "stats";
        else if (!strcmp(choice, "8")) args[0] = "seed";
        else if (!strcmp(choice, "9")) args[0] = "trash";
        else if (!strcmp(choice, "12")) args[0] = "unpin";
        else if (!strcmp(choice, "10") || !strcmp(choice, "11")) {
            args[0] = !strcmp(choice, "10") ? "restore" : "pin";
            if (!prompt("评论 ID> ", id, sizeof id)) continue;
            args[count++] = id;
        }
        else { report(INVALID, false); continue; }

        Result result = opts->path ? run_command(opts, count, args) : execute(tree, opts, count, args);
        if (result != OK) report(result, false);
    }
}

static int lock_store(const char *path)
{
    const char suffix[] = ".lock";
    size_t n = strlen(path);
    char *lock_path = malloc(n + sizeof suffix);
    if (!lock_path) return -1;
    memcpy(lock_path, path, n);
    memcpy(lock_path + n, suffix, sizeof suffix);
    int fd = open(lock_path, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    free(lock_path);
    if (fd < 0) return -1;
    struct flock requested = {.l_type = F_WRLCK, .l_whence = SEEK_SET};
    int result;
    do result = fcntl(fd, F_SETLKW, &requested); while (result == -1 && errno == EINTR);
    if (result == -1) {
        close(fd);
        return -1;
    }
    return fd;
}

static Result run_command(const Options *opts, int argc, char **argv)
{
    Comments tree = {.next_id = 1};
    Result result = OK;
    int lock = -1;
    if (opts->path) {
        lock = lock_store(opts->path);
        if (lock < 0) result = IO;
        else {
            struct stat st;
            if (lstat(opts->path, &st) == 0)
                result = S_ISREG(st.st_mode) ? comments_load(&tree, opts->path) : IO;
            else if (errno != ENOENT) result = IO;
        }
    }

    if (result == OK) result = execute(&tree, opts, argc, argv);
    comments_clear(&tree);
    if (lock >= 0) close(lock);
    return result;
}

int main(int argc, char **argv)
{
    Options opts = {.path = "comments.tsv"};
    int position = 1;
    while (position < argc) {
        const char *arg = argv[position];
        if (!strcmp(arg, "--json")) opts.json = true;
        else if (!strcmp(arg, "--memory")) opts.path = NULL;
        else if (!strcmp(arg, "--help")) { usage(); return 0; }
        else if (!strcmp(arg, "--db")) {
            if (++position == argc || !*argv[position]) { report(INVALID, opts.json); return INVALID; }
            opts.path = argv[position];
        } else break;
        ++position;
    }
    if (position == argc && opts.json) { report(INVALID, true); return INVALID; }

    if (position == argc) {
        Comments tree = {.next_id = 1};
        bool ok = menu(&tree, &opts);
        comments_clear(&tree);
        return ok ? OK : IO;
    }
    Result result = run_command(&opts, argc - position, argv + position);
    if (result != OK) report(result, opts.json);
    return result;
}
