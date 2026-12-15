CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror
PYTHON ?= python3
BUILD ?= build
DB ?= comments.tsv
PORT ?= 8787

.PHONY: all test web demo clean

all: $(BUILD)/comment-tree

$(BUILD)/comment-tree: src/main.c src/comments.c src/comments.h
	mkdir -p "$(BUILD)"
	$(CC) $(CFLAGS) src/main.c src/comments.c -o "$@"

test: $(BUILD)/comment-tree
	PYTHONDONTWRITEBYTECODE=1 COMMENT_TREE_BIN="$(BUILD)/comment-tree" $(PYTHON) -m unittest discover -s tests -v

web: $(BUILD)/comment-tree
	$(PYTHON) server.py --db "$(DB)" --port "$(PORT)" --binary "$(BUILD)/comment-tree"

demo: $(BUILD)/comment-tree
	$(PYTHON) server.py --seed --db "$(DB)" --binary "$(BUILD)/comment-tree"

clean:
	rm -rf "$(BUILD)"
