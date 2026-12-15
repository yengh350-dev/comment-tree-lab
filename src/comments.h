#ifndef COMMENTS_H
#define COMMENTS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

enum { MAX_DEPTH = 3, MAX_AUTHOR = 32, MAX_TEXT = 400 };

typedef struct Comment Comment;
typedef struct {
    Comment *first, *last;
    size_t size;
} Branch;

struct Comment {
    uint32_t id, likes;
    uint64_t created, archived_at;
    unsigned depth;
    size_t replies;
    char author[MAX_AUTHOR * 4 + 1];
    char text[MAX_TEXT * 4 + 1];
    Comment *parent, *previous, *next, *hash_next;
    Branch children;
};

typedef struct {
    Branch roots, trash;
    Comment **buckets;
    size_t capacity, stored, count, levels[MAX_DEPTH];
    uint64_t likes;
    uint32_t next_id, pinned;
} Comments;

typedef enum { ORDER_OLD, ORDER_NEW, ORDER_HOT } Order;
typedef enum { OK, INVALID, MISSING, TOO_DEEP, UNAVAILABLE, BAD_DATA, IO, PARENT_ARCHIVED, PIN_CHANGED } Result;
typedef bool (*Visitor)(const Comment *, void *);

Comment *comments_find(const Comments *, uint32_t id);
Result comments_add(Comments *, uint32_t parent, const char *author, const char *text,
                    uint32_t *id);
Result comments_delete(Comments *, uint32_t id, size_t *removed);
Result comments_restore(Comments *, uint32_t id, size_t *restored);
Result comments_pin(Comments *, uint32_t id);
Result comments_like(Comments *, uint32_t id, uint32_t *likes);
bool comments_walk(const Branch *, Order, Visitor, void *);
bool comments_walk_roots(const Comments *, Order, Visitor, void *);
void comments_clear(Comments *);
Result comments_load(Comments *, const char *path);
Result comments_save(const Comments *, const char *path);
Result comments_demo(Comments *, const char *topic);
bool parse_u64(const char *, uint64_t *);
bool comment_text_valid(const char *, size_t max_characters);

#endif
