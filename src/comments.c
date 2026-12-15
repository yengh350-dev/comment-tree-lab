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

Comment *comments_find(const Comments *tree, uint32_t id)
{
    if (!tree->capacity || !id) return NULL;
    Comment *node = tree->buckets[bucket_for(id, tree->capacity)];
    while (node && node->id != id) node = node->hash_next;
    return node;
}

static bool reserve_index(Comments *tree)
{
    if (tree->capacity && tree->count < tree->capacity / 2) return true;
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
                     uint32_t likes, const char *author, const char *text)
{
    if (!comment_text_valid(author, MAX_AUTHOR) || !comment_text_valid(text, MAX_TEXT)) return INVALID;
    Comment *parent = comments_find(tree, parent_id);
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
    Branch *siblings = parent ? &parent->children : &tree->roots;
    node->previous = siblings->last;
    if (siblings->last) siblings->last->next = node;
    else siblings->first = node;
    siblings->last = node;
    ++siblings->size;

    size_t slot = bucket_for(id, tree->capacity);
    node->hash_next = tree->buckets[slot];
    tree->buckets[slot] = node;
    ++tree->count;
    ++tree->levels[node->depth - 1];
    tree->likes += likes;
    for (Comment *ancestor = parent; ancestor; ancestor = ancestor->parent) ++ancestor->replies;
    return OK;
}

Result comments_add(Comments *tree, uint32_t parent, const char *author, const char *text,
                    uint32_t *id)
{
    if (tree->next_id == UINT32_MAX) return UNAVAILABLE;
    time_t now = time(NULL);
    Result result = insert(tree, tree->next_id, parent, now < 0 ? 0 : (uint64_t)now, 0, author, text);
    if (result == OK) *id = tree->next_id++;
    return result;
}

static void erase_subtree(Comments *tree, Comment *node)
{
    Comment *child = node->children.first;
    while (child) {
        Comment *next = child->next;
        erase_subtree(tree, child);
        child = next;
    }
    Comment **link = &tree->buckets[bucket_for(node->id, tree->capacity)];
    while (*link != node) link = &(*link)->hash_next;
    *link = node->hash_next;
    --tree->count;
    --tree->levels[node->depth - 1];
    tree->likes -= node->likes;
    free(node);
}

Result comments_delete(Comments *tree, uint32_t id, size_t *removed)
{
    Comment *node = comments_find(tree, id);
    if (!node) return MISSING;
    Branch *siblings = node->parent ? &node->parent->children : &tree->roots;
    if (node->previous) node->previous->next = node->next;
    else siblings->first = node->next;
    if (node->next) node->next->previous = node->previous;
    else siblings->last = node->previous;
    --siblings->size;

    *removed = node->replies + 1;
    for (Comment *ancestor = node->parent; ancestor; ancestor = ancestor->parent)
        ancestor->replies -= *removed;
    erase_subtree(tree, node);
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

bool comments_walk(const Branch *branch, Order order, Visitor visit, void *context)
{
    if (order == ORDER_OLD || branch->size < 2) {
        for (const Comment *node = branch->first; node; node = node->next)
            if (!visit(node, context) || !comments_walk(&node->children, order, visit, context))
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
        ok = visit(nodes[i], context) && comments_walk(&nodes[i]->children, order, visit, context);
    free(nodes);
    return ok;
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

static bool save_node(const Comment *node, void *context)
{
    FILE *out = context;
    return fprintf(out, "%" PRIu32 "\t%" PRIu32 "\t%" PRIu64 "\t%" PRIu32 "\t%s\t%s\n",
                   node->id, node->parent ? node->parent->id : 0, node->created, node->likes,
                   node->author, node->text) >= 0;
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
        ok = fprintf(out, "COMMENT-TREE\t1\t%" PRIu32 "\n", tree->next_id) >= 0 &&
             comments_walk(&tree->roots, ORDER_OLD, save_node, out) &&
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
    const char signature[] = "COMMENT-TREE\t1\t";
    uint64_t next;
    if (read_count <= (ssize_t)sizeof signature || line[read_count - 1] != '\n' ||
        memchr(line, '\0', (size_t)read_count) || strncmp(line, signature, sizeof signature - 1))
        goto done;
    line[read_count - 1] = '\0';
    if (!parse_u64(line + sizeof signature - 1, &next) || !next || next > UINT32_MAX) goto done;
    while ((read_count = getline(&line, &capacity, in)) >= 0) {
        char *part[6];
        uint64_t id, parent, created, likes;
        if (!read_count || read_count > MAX_AUTHOR * 4 + MAX_TEXT * 4 + 96 ||
            line[read_count - 1] != '\n' || memchr(line, '\0', (size_t)read_count))
            goto done;
        line[read_count - 1] = '\0';
        if (!fields(line, part, 6) || !parse_u64(part[0], &id) || !id || id >= next ||
            comments_find(tree, (uint32_t)id) || !parse_u64(part[1], &parent) || parent >= id ||
            !parse_u64(part[2], &created) || created > UINT64_C(253402300799) ||
            !parse_u64(part[3], &likes) || likes > UINT32_MAX)
            goto done;
        Result inserted = insert(tree, (uint32_t)id, (uint32_t)parent, created, (uint32_t)likes, part[4], part[5]);
        if (inserted != OK) {
            if (inserted == UNAVAILABLE) result = UNAVAILABLE;
            goto done;
        }
    }
    if (ferror(in)) result = IO;
    else {
        tree->next_id = (uint32_t)next;
        result = OK;
    }
done:
    free(line);
    fclose(in);
    if (result != OK) comments_clear(tree);
    return result;
}

Result comments_demo(Comments *tree)
{
    if (tree->next_id != 1 || tree->count) return INVALID;
    const struct {
        uint32_t parent, likes;
        const char *author, *body;
    } rows[] = {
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
    time_t now = time(NULL);
    uint64_t base = now > 1800 ? (uint64_t)now - 1800 : 0;
    for (size_t i = 0; i < sizeof rows / sizeof rows[0]; ++i) {
        Result result = insert(tree, tree->next_id, rows[i].parent, base + 90 * i, rows[i].likes,
                               rows[i].author, rows[i].body);
        if (result != OK) {
            comments_clear(tree);
            return result;
        }
        ++tree->next_id;
    }
    return OK;
}
