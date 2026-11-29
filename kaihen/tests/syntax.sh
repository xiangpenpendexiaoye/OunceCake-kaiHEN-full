#!/bin/sh
# Type-checks the dumper on the host against tests/mock, so typos and type
# mismatches are caught without a Switch 2 toolchain. copy.c needs libarchive
# and is checked by archive_test.py instead.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
source_dir="$here/../source"
mock_dir="$here/mock"
cc=${CC:-cc}
status=0

for file in main oz_ncm oz_nacp oz_es oz_error oz_mount oz_text oz_font_cjk ui log; do
    # The mock expands the dispatch options away, so locals that only appear
    # inside ".buffers = {...}" look unused here; the real build uses them.
    if ! $cc -std=c11 -D_GNU_SOURCE -O2 -Wall -Wextra -Werror \
        -Wno-unused-variable -Wno-unused-but-set-variable \
        -I"$mock_dir" -fsyntax-only "$source_dir/$file.c"; then
        echo "syntax: $file.c failed" >&2
        status=1
    fi
done

exit $status
