#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
#
# Install the handuPHASE pre-commit hook into this clone. The installed hook is a small shim that
# runs tools/hooks/pre-commit from the working tree, so later changes to the checks take effect
# without reinstalling. An existing pre-commit hook that is not the shim is kept unless --force is
# given.
#
# Usage: sh tools/hooks/install.sh [--force]

set -eu

force=0
case "${1:-}" in
    "") ;;
    --force) force=1 ;;
    *) echo "usage: sh tools/hooks/install.sh [--force]" >&2; exit 2 ;;
esac

root=$(git rev-parse --show-toplevel)
cd "$root"
hooks_dir=$(git rev-parse --git-path hooks)
target="$hooks_dir/pre-commit"
marker="handuPHASE pre-commit shim"

if [ -e "$target" ] && ! grep -q "$marker" "$target" && [ "$force" -ne 1 ]; then
    echo "install: $target already exists and is not the handuPHASE shim; rerun with --force to replace it" >&2
    exit 1
fi

mkdir -p "$hooks_dir"
cat > "$target" <<'EOF'
#!/bin/sh
# handuPHASE pre-commit shim (installed by tools/hooks/install.sh)
root=$(git rev-parse --show-toplevel) || exit 2
exec sh "$root/tools/hooks/pre-commit" "$@"
EOF
chmod +x "$target"
echo "install: pre-commit hook installed at $target"
