#!/bin/sh
# Run from the repository root after make.
set -eu
directory=$(mktemp -d)
trap 'rm -rf "$directory"' EXIT HUP INT TERM
db="$directory/comments.tsv"
./build/comment-tree --db "$db" seed
./build/comment-tree --db "$db" list hot
./build/comment-tree --db "$db" find 3
./build/comment-tree --db "$db" delete 2
./build/comment-tree --db "$db" stats
