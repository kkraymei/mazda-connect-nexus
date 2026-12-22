# SPDX-License-Identifier: AGPL-3.0-or-later
# OEM smdb-read whole-table format: "name (type, size): value".
BEGIN { n = split(fields, names, " "); for (i = 1; i <= n; i++) wanted[names[i]] = 1 }
/^[[:space:]]*[A-Za-z_][A-Za-z0-9_]*[[:space:]]*\([^)]*\):[[:space:]]*[+-]?[0-9]+[[:space:]]*$/ {
    name = $0; sub(/^[[:space:]]*/, "", name); sub(/[[:space:]]*\(.*/, "", name)
    if (!(name in wanted)) next
    value = $0; sub(/^[^:]*:[[:space:]]*/, "", value); sub(/[[:space:]]*$/, "", value)
    out = out " " name "=" value
}
END {
    if (out == "") exit 1
    printf "SMDB %s available%s\n", table, out
}
