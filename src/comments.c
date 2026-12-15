#define _POSIX_C_SOURCE 200809L
#include "comments.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

bool parse_u64(const char *s, uint64_t *value)
{
    if (!*s) return false;
    uint64_t number = 0;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9') return false;
        unsigned digit = (unsigned)(*s - '0');
        if (number > (UINT64_MAX - digit) / 10) return false;
        number = 10 * number + digit;
    }
    *value = number;
    return true;
}

bool comment_text_valid(const char *s, size_t max_characters)
{
    const unsigned char *p = (const unsigned char *)s;
    size_t count = 0;
    bool visible = false;
    while (*p) {
        unsigned first = *p++;
        unsigned continuation = 0;
        uint32_t scalar = first;
        if (first >= 0xc2 && first <= 0xdf) {
            continuation = 1;
            scalar = first & 0x1f;
        } else if (first >= 0xe0 && first <= 0xef) {
            continuation = 2;
            scalar = first & 0x0f;
        } else if (first >= 0xf0 && first <= 0xf4) {
            continuation = 3;
            scalar = first & 7;
        } else if (first >= 0x80) return false;
        static const uint32_t minimum[] = {0, 0x80, 0x800, 0x10000};
        for (unsigned i = 0; i < continuation; ++i) {
            if ((*p & 0xc0) != 0x80) return false;
            scalar = (scalar << 6) | (*p++ & 0x3f);
        }
        if (scalar < minimum[continuation] || scalar < 32 || (scalar >= 127 && scalar <= 159) ||
            (scalar >= 0xd800 && scalar <= 0xdfff) || scalar > 0x10ffff || ++count > max_characters)
            return false;
        if (scalar != 0x20 && scalar != 0xa0 && scalar != 0x3000) visible = true;
    }
    return visible;
}

static size_t bucket_for(uint32_t id, size_t capacity)
{
    return ((uint32_t)(id * UINT32_C(2654435761))) & (capacity - 1);
}

static Comment *find_any(const Comments *tree, uint32_t id)
{
    if (!tree->capacity || !id) return NULL;
    Comment *node = tree->buckets[bucket_for(id, tree->capacity)];
    while (node && node->id != id) node = node->hash_next;
    return node;
}

static bool visible(const Comment *node)
{
    for (; node; node = node->parent)
        if (node->archived_at) return false;
    return true;
}

Comment *comments_find(const Comments *tree, uint32_t id)
{
    Comment *node = find_any(tree, id);
    return visible(node) ? node : NULL;
}

static void splice(Branch *branch, Comment *node, Comment *before)
{
    node->next = before;
    node->previous = before ? before->previous : branch->last;
    if (node->previous) node->previous->next = node;
    else branch->first = node;
    if (before) before->previous = node;
    else branch->last = node;
    ++branch->size;
}

static void unlink_node(Branch *branch, Comment *node)
{
    if (node->previous) node->previous->next = node->next;
    else branch->first = node->next;
    if (node->next) node->next->previous = node->previous;
    else branch->last = node->previous;
    --branch->size;
}

static Branch *branch_of(Comments *tree, const Comment *node)
{
    return node->parent ? &node->parent->children : &tree->roots;
}

static void adjust_ancestors(Comment *ancestor, size_t amount, bool add)
{
    for (; ancestor; ancestor = ancestor->parent) {
        if (add) ancestor->replies += amount;
        else ancestor->replies -= amount;
        if (ancestor->archived_at) break;
    }
}

static void count_node(Comments *tree, const Comment *node, bool add)
{
    if (add) {
        ++tree->count;
        ++tree->levels[node->depth - 1];
        tree->likes += node->likes;
    } else {
        --tree->count;
        --tree->levels[node->depth - 1];
        tree->likes -= node->likes;
    }
}

static void count_subtree(Comments *tree, const Comment *node, bool add)
{
    count_node(tree, node, add);
    for (const Comment *child = node->children.first; child; child = child->next)
        count_subtree(tree, child, add);
}

static bool reserve_index(Comments *tree)
{
    if (tree->capacity && tree->stored < tree->capacity / 2) return true;
    if (tree->capacity > SIZE_MAX / 2 / sizeof(Comment *)) return false;
    size_t capacity = tree->capacity ? tree->capacity * 2 : 16;
    Comment **buckets = calloc(capacity, sizeof *buckets);
    if (!buckets) return false;
    for (size_t i = 0; i < tree->capacity; ++i) {
        Comment *node = tree->buckets[i];
        while (node) {
            Comment *next = node->hash_next;
            size_t slot = bucket_for(node->id, capacity);
            node->hash_next = buckets[slot];
            buckets[slot] = node;
            node = next;
        }
    }
    free(tree->buckets);
    tree->buckets = buckets;
    tree->capacity = capacity;
    return true;
}

static Result insert(Comments *tree, uint32_t id, uint32_t parent_id, uint64_t created,
                     uint32_t likes, uint64_t archived_at, const char *author, const char *text)
{
    if (!comment_text_valid(author, MAX_AUTHOR) || !comment_text_valid(text, MAX_TEXT)) return INVALID;
    Comment *parent = find_any(tree, parent_id);
    if (parent_id && !parent) return MISSING;
    if (parent && parent->depth == MAX_DEPTH) return TOO_DEEP;
    if (!reserve_index(tree)) return UNAVAILABLE;
    Comment *node = calloc(1, sizeof *node);
    if (!node) return UNAVAILABLE;

    node->id = id;
    node->parent = parent;
    node->depth = parent ? parent->depth + 1 : 1;
    node->created = created;
    node->likes = likes;
    strcpy(node->author, author);
    strcpy(node->text, text);
    node->archived_at = archived_at;
    if (archived_at) splice(&tree->trash, node, NULL);
    else {
        splice(branch_of(tree, node), node, NULL);
        adjust_ancestors(parent, 1, true);
    }

    size_t slot = bucket_for(id, tree->capacity);
    node->hash_next = tree->buckets[slot];
    tree->buckets[slot] = node;
    ++tree->stored;
    if (visible(node)) count_node(tree, node, true);
    return OK;
}

Result comments_add(Comments *tree, uint32_t parent, const char *author, const char *text,
                    uint32_t *id)
{
    if (tree->next_id == UINT32_MAX) return UNAVAILABLE;
    if (parent && !comments_find(tree, parent)) return MISSING;
    time_t now = time(NULL);
    Result result = insert(tree, tree->next_id, parent, now < 0 ? 0 : (uint64_t)now, 0, 0, author, text);
    if (result == OK) *id = tree->next_id++;
    return result;
}

Result comments_delete(Comments *tree, uint32_t id, size_t *removed)
{
    Comment *node = comments_find(tree, id);
    if (!node) return MISSING;

    *removed = node->replies + 1;
    unlink_node(branch_of(tree, node), node);
    adjust_ancestors(node->parent, *removed, false);
    count_subtree(tree, node, false);

    time_t now = time(NULL);
    node->archived_at = now > 0 ? (uint64_t)now : 1;
    splice(&tree->trash, node, NULL);
    if (tree->pinned == id) tree->pinned = 0;
    return OK;
}

Result comments_restore(Comments *tree, uint32_t id, size_t *restored)
{
    Comment *node = find_any(tree, id);
    if (!node || !node->archived_at) return MISSING;
    if (node->parent && !visible(node->parent)) return PARENT_ARCHIVED;

    unlink_node(&tree->trash, node);
    node->archived_at = 0;
    Branch *branch = branch_of(tree, node);
    Comment *previous = branch->last;
    while (previous && previous->id > node->id) previous = previous->previous;
    splice(branch, node, previous ? previous->next : branch->first);

    *restored = node->replies + 1;
    adjust_ancestors(node->parent, *restored, true);
    count_subtree(tree, node, true);
    return OK;
}

Result comments_pin(Comments *tree, uint32_t id)
{
    if (id) {
        Comment *node = comments_find(tree, id);
        if (!node) return MISSING;
        if (node->parent) return INVALID;
    }
    tree->pinned = id;
    return OK;
}

Result comments_like(Comments *tree, uint32_t id, uint32_t *likes)
{
    Comment *node = comments_find(tree, id);
    if (!node) return MISSING;
    if (node->likes == UINT32_MAX) return UNAVAILABLE;
    *likes = ++node->likes;
    ++tree->likes;
    return OK;
}

static int compare_new(const void *left, const void *right)
{
    const Comment *a = *(const Comment *const *)left, *b = *(const Comment *const *)right;
    if (a->created != b->created) return a->created > b->created ? -1 : 1;
    return (b->id > a->id) - (b->id < a->id);
}

static int compare_hot(const void *left, const void *right)
{
    const Comment *a = *(const Comment *const *)left, *b = *(const Comment *const *)right;
    if (a->likes != b->likes) return a->likes > b->likes ? -1 : 1;
    return compare_new(left, right);
}

static bool walk(const Branch *branch, Order order, Visitor visit, void *context,
                 const Comment *skip)
{
    if (order == ORDER_OLD || branch->size < 2) {
        for (const Comment *node = branch->first; node; node = node->next)
            if (node != skip && (!visit(node, context) || !walk(&node->children, order, visit, context, NULL)))
                return false;
        return true;
    }
    if (branch->size > SIZE_MAX / sizeof(const Comment *)) return false;
    const Comment **nodes = malloc(branch->size * sizeof *nodes);
    if (!nodes) return false;
    size_t index = 0;
    for (const Comment *node = branch->first; node; node = node->next) nodes[index++] = node;
    qsort(nodes, branch->size, sizeof *nodes, order == ORDER_HOT ? compare_hot : compare_new);
    bool ok = true;
    for (size_t i = 0; i < branch->size && ok; ++i)
        if (nodes[i] != skip)
            ok = visit(nodes[i], context) && walk(&nodes[i]->children, order, visit, context, NULL);
    free(nodes);
    return ok;
}

bool comments_walk(const Branch *branch, Order order, Visitor visit, void *context)
{
    return walk(branch, order, visit, context, NULL);
}

bool comments_walk_roots(const Comments *tree, Order order, Visitor visit, void *context)
{
    Comment *pinned = comments_find(tree, tree->pinned);
    if (pinned && (!visit(pinned, context) || !comments_walk(&pinned->children, order, visit, context)))
        return false;
    return walk(&tree->roots, order, visit, context, pinned);
}

void comments_clear(Comments *tree)
{
    // Releasing through the index visits each allocated node once.
    for (size_t i = 0; i < tree->capacity; ++i) {
        Comment *node = tree->buckets[i];
        while (node) {
            Comment *next = node->hash_next;
            free(node);
            node = next;
        }
    }
    free(tree->buckets);
    *tree = (Comments){.next_id = 1};
}

static int compare_id(const void *left, const void *right)
{
    const Comment *a = *(const Comment *const *)left, *b = *(const Comment *const *)right;
    return (a->id > b->id) - (a->id < b->id);
}

static bool save_nodes(const Comments *tree, FILE *out)
{
    if (!tree->stored) return true;
    if (tree->stored > SIZE_MAX / sizeof(const Comment *)) return false;
    const Comment **nodes = malloc(tree->stored * sizeof *nodes);
    if (!nodes) return false;
    size_t count = 0;
    for (size_t i = 0; i < tree->capacity; ++i)
        for (const Comment *node = tree->buckets[i]; node; node = node->hash_next)
            nodes[count++] = node;

    // Parents always have smaller IDs, even when they are in the trash.
    qsort(nodes, count, sizeof *nodes, compare_id);
    bool ok = true;
    for (size_t i = 0; i < count && ok; ++i) {
        const Comment *node = nodes[i];
        ok = fprintf(out, "%" PRIu32 "\t%" PRIu32 "\t%" PRIu64 "\t%" PRIu32 "\t%" PRIu64 "\t%s\t%s\n",
                     node->id, node->parent ? node->parent->id : 0, node->created,
                     node->likes, node->archived_at, node->author, node->text) >= 0;
    }
    free(nodes);
    return ok;
}

Result comments_save(const Comments *tree, const char *path)
{
    const char suffix[] = ".tmp.XXXXXX";
    size_t n = strlen(path);
    char *temp = malloc(n + sizeof suffix);
    if (!temp) return UNAVAILABLE;
    memcpy(temp, path, n);
    memcpy(temp + n, suffix, sizeof suffix);
    int fd = mkstemp(temp);
    FILE *out = fd < 0 ? NULL : fdopen(fd, "w");
    bool ok = false;
    if (out) {
        ok = fprintf(out, "COMMENT-TREE\t2\t%" PRIu32 "\t%" PRIu32 "\n", tree->next_id, tree->pinned) >= 0 &&
             save_nodes(tree, out) &&
             fflush(out) == 0 && fsync(fd) == 0;
        if (fclose(out) != 0) ok = false;
        if (ok) ok = rename(temp, path) == 0;
    } else if (fd >= 0) close(fd);
    if (fd >= 0 && !ok) unlink(temp);
    free(temp);
    return ok ? OK : IO;
}

static bool fields(char *line, char *parts[], size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        parts[i] = line;
        char *tab = strchr(line, '\t');
        if (i == count - 1) return tab == NULL;
        if (!tab) return false;
        *tab = '\0';
        line = tab + 1;
    }
    return false;
}

Result comments_load(Comments *tree, const char *path)
{
    FILE *in = fopen(path, "r");
    if (!in) return IO;
    Result result = BAD_DATA;
    char *line = NULL;
    size_t capacity = 0;
    ssize_t read_count = getline(&line, &capacity, in);
    uint64_t next, pinned = 0;
    if (read_count <= 0 || line[read_count - 1] != '\n' || memchr(line, '\0', (size_t)read_count)) goto done;
    line[read_count - 1] = '\0';
    const char old_signature[] = "COMMENT-TREE\t1\t";
    bool legacy = strncmp(line, old_signature, sizeof old_signature - 1) == 0;
    const char *signature = legacy ? "COMMENT-TREE\t1\t" : "COMMENT-TREE\t2\t";
    size_t prefix = strlen(signature);
    char *header[2];
    if (strncmp(line, signature, prefix) ||
        !fields(line + prefix, header, legacy ? 1 : 2) ||
        !parse_u64(header[0], &next) || !next || next > UINT32_MAX ||
        (!legacy && (!parse_u64(header[1], &pinned) || pinned >= next))) goto done;

    while ((read_count = getline(&line, &capacity, in)) >= 0) {
        char *part[7];
        uint64_t id, parent, created, likes, archived_at = 0;
        if (!read_count || read_count > MAX_AUTHOR * 4 + MAX_TEXT * 4 + 112 ||
            line[read_count - 1] != '\n' || memchr(line, '\0', (size_t)read_count))
            goto done;
        line[read_count - 1] = '\0';
        if (!fields(line, part, legacy ? 6 : 7) || !parse_u64(part[0], &id) || !id || id >= next ||
            find_any(tree, (uint32_t)id) || !parse_u64(part[1], &parent) || parent >= id ||
            !parse_u64(part[2], &created) || created > UINT64_C(253402300799) ||
            !parse_u64(part[3], &likes) || likes > UINT32_MAX ||
            (!legacy && (!parse_u64(part[4], &archived_at) || archived_at > UINT64_C(253402300799))))
            goto done;
        size_t author = legacy ? 4 : 5;
        Result inserted = insert(tree, (uint32_t)id, (uint32_t)parent, created, (uint32_t)likes,
                                 archived_at, part[author], part[author + 1]);
        if (inserted != OK) {
            if (inserted == UNAVAILABLE) result = UNAVAILABLE;
            goto done;
        }
    }
    if (ferror(in)) result = IO;
    else if (comments_pin(tree, (uint32_t)pinned) == OK) {
        tree->next_id = (uint32_t)next;
        result = OK;
    }
done:
    free(line);
    fclose(in);
    if (result != OK) comments_clear(tree);
    return result;
}

Result comments_demo(Comments *tree, const char *topic)
{
    if (tree->next_id != 1 || tree->stored) return INVALID;
    typedef struct {
        uint32_t parent, likes;
        const char *author, *body;
    } DemoRow;
    static const DemoRow ride[] = {
        {0, 17, "鹭江骑车记", "周末去江边，南岸这段新铺的路面很平。想看完整路线可以在下面留言。"},
        {1, 8, "北桥阿梨", "折返点是在轮渡码头吗？我上次到了桥底就找不到入口了。"},
        {2, 5, "鹭江骑车记", "是轮渡码头。从桥底出来靠左，沿着红色慢行道再骑三分钟。"},
        {1, 3, "雨后放晴", "谢谢提醒！周日上午去，顺便试下那家河边咖啡。"},
        {0, 12, "耳机里的风", "试过北岸和南岸，逆风的时候南岸有树挡一下，确实舒服一些。"},
        {5, 2, "小顾", "东边工地还在围挡，要去北岸的话记得提前从公园绕。"},
        {0, 4, "半杯燕麦拿铁", "片尾那一截是落日吗？水面好亮。"},
        {7, 1, "鹭江骑车记", "是的，接近五点半拍的。再晚十分钟太阳就被桥挡住了。"},
        {0, 0, "青石路口", "路线有补水点吗？想带小朋友骑半程。"},
    };
    static const DemoRow library[] = {
        {0, 11, "食堂边的阿评", "这周图书馆闭馆改到十点半，有人知道自习室也延长吗？"},
        {1, 4, "南门小贺", "三楼自习区延到十点半，四楼阅览室还是九点半。"},
        {2, 2, "食堂边的阿评", "明白了，谢谢。我今晚搬去三楼。"},
        {0, 6, "庞同学", "西侧门九点之后锁了，晚走的话记得从大厅出来。"},
        {4, 3, "旧书摊", "昨天十点出去，北门那边也还开着。"},
    };
    static const DemoRow club[] = {
        {0, 9, "周教练", "周六下午三点在东操场集合。先做二十分钟热身，再分组对抗。"},
        {1, 5, "慢半拍", "有两个人课后才过来，让他们直接去东操场行吗？"},
        {2, 1, "周教练", "可以，来晚的先去边线热身，别直接上场。"},
        {0, 7, "阿振", "器材室那袋训练背心我先去领，缺码的话在群里说一声。"},
        {4, 2, "五月", "我带个备用打气筒，去年那支皮管漏气了。"},
    };
    const DemoRow *rows = ride;
    size_t count = sizeof ride / sizeof ride[0];
    if (!strcmp(topic, "library")) {
        rows = library;
        count = sizeof library / sizeof library[0];
    } else if (!strcmp(topic, "club")) {
        rows = club;
        count = sizeof club / sizeof club[0];
    } else if (strcmp(topic, "ride")) return INVALID;
    time_t now = time(NULL);
    uint64_t base = now > 1800 ? (uint64_t)now - 1800 : 0;
    for (size_t i = 0; i < count; ++i) {
        Result result = insert(tree, tree->next_id, rows[i].parent, base + 90 * i, rows[i].likes, 0,
                               rows[i].author, rows[i].body);
        if (result != OK) {
            comments_clear(tree);
            return result;
        }
        ++tree->next_id;
    }
    return OK;
}
