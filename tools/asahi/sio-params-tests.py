#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Which boot-table list the SIO driver sends for the protocol its firmware reports.

Runs the driver's own sio_dt_params_name() and sio_t6030_check_params() over
fake device-tree lists: a protocol-9 firmware takes a valid -v9 list (the
earlier tables a loader builds beside a high-window SIO's first list), and the
first list as before when there is none or it is not valid; a protocol-10
firmware is unchanged.
"""

import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

SOURCE = Path(__file__).resolve().parents[2] / "drivers/dma/apple-sio.c"

MUTATIONS = {
    # Send the -v9 list without checking it.
    "v9-unchecked": (
        "\t\tif (!sio_t6030_check_node(np, \"apple,sio-firmware-params-v9\", sio_v9_tables,\n"
        "\t\t\t\t\t  ARRAY_SIZE(sio_v9_tables)))\n",
        "\t\tif (1)\n",
    ),
    # Check the -v9 list against the protocol-10 sizes.
    "v9-with-v10-sizes": (
        "\"apple,sio-firmware-params-v9\", sio_v9_tables,\n"
        "\t\t\t\t\t  ARRAY_SIZE(sio_v9_tables)))",
        "\"apple,sio-firmware-params-v9\", sio_t6030_tables,\n"
        "\t\t\t\t\t  ARRAY_SIZE(sio_t6030_tables)))",
    ),
    # Take the -v9 list for any protocol but 10.
    "v9-any-protocol": (
        "\tif (sio->protocol == 9) {\n\t\tif (!sio_t6030_check_node(np, \"apple,sio-firmware-params-v9\"",
        "\tif (sio->protocol != 10) {\n\t\tif (!sio_t6030_check_node(np, \"apple,sio-firmware-params-v9\"",
    ),
}

HARNESS = r"""
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t u32;
typedef uint64_t u64;
#define BIT_ULL(n) (1ULL << (n))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define check_add_overflow(a, b, d) __builtin_add_overflow(a, b, d)

struct device_node { int unused; };
struct device { struct device_node *of_node; };
struct sio_data { struct device *dev; int protocol; bool tables_mismatch; };

/* DEFINITIONS */

/* The fake device tree: named lists, and the one window the loader mapped. */
struct prop { const char *name; const u32 *params; unsigned int n; };
static struct prop props[4];
static const struct sio_t6030_window window = { 0x10000010000ull, 0x40000 };

static int sio_t6030_check_node(struct device_node *np, const char *propname,
				const struct sio_table_size *tables, unsigned int ntables)
{
	(void)np;
	for (unsigned int i = 0; i < ARRAY_SIZE(props); i++)
		if (props[i].name && !strcmp(props[i].name, propname))
			return sio_t6030_check_params(props[i].params, props[i].n, &window, 1,
						      tables, ntables);
	return -EINVAL;
}

/* SELECTION */

#define W 0x10000010ul	/* the window's first page */
/* The high-window list a loader gives the J414s's SIO: six 36-byte shims, nine types, no 0x0b. */
static const u32 high[] = {
	0x1e, W, 0x1f, 0x30, 0x0f, W + 1, 0x10, 0x1e000, 0x30d, W + 0x20, 0x30e, 0x4000,
	0x1a, W + 0x24, 0x1b, 4 * 16, 0x22, W + 0x24, 0x23, 6 * 36, 0x1c, W + 0x24, 0x1d, 9 * 8,
};
/* Its -v9 list: the earlier tables, the others shared. */
static const u32 v9[] = {
	0x1e, W, 0x1f, 0x30, 0x0b, W + 0x24, 0x0c, 0x1b80, 0x0f, W + 1, 0x10, 0x1e000,
	0x30d, W + 0x20, 0x30e, 0x4000, 0x1a, W + 0x24, 0x1b, 4 * 16,
	0x22, W + 0x26, 0x23, 5 * 32, 0x1c, W + 0x26, 0x1d, 8 * 8,
};
/* The same, with its shims outside every window the loader mapped. */
static const u32 v9_outside[] = {
	0x1e, W, 0x1f, 0x30, 0x0f, W + 1, 0x10, 0x1e000, 0x30d, W + 0x20, 0x30e, 0x4000,
	0x1a, W + 0x24, 0x1b, 4 * 16, 0x22, W + 0x100, 0x23, 5 * 32, 0x1c, W + 0x26, 0x1d, 8 * 8,
};

static void set(int i, const char *name, const u32 *p, unsigned int n)
{
	props[i] = (struct prop){ name, p, n };
}

static const char *pick(int protocol)
{
	struct device_node np;
	struct device dev = { &np };
	struct sio_data sio = { &dev, protocol, false };
	const char *name = sio_dt_params_name(&sio);

	assert(!name == sio.tables_mismatch);
	return name;
}

#define FIRST "apple,sio-firmware-params"
#define V9 "apple,sio-firmware-params-v9"
#define V10 "apple,sio-firmware-params-v10"

int main(void)
{
	/* 1. A protocol-9 firmware remapped high takes the -v9 list. */
	set(0, FIRST, high, ARRAY_SIZE(high));
	set(1, V9, v9, ARRAY_SIZE(v9));
	assert(!strcmp(pick(9), V9));

	/* 2. Any other protocol keeps the first list: the -v9 one is not for it. */
	assert(!strcmp(pick(8), FIRST));
	assert(!strcmp(pick(10), FIRST));

	/* 3. An older loader (no -v9 list): the first list, as before. */
	set(1, NULL, NULL, 0);
	assert(!strcmp(pick(9), FIRST));

	/* 4. A -v9 list with the high-window sizes, or outside the mapped window: the first list. */
	set(1, V9, high, ARRAY_SIZE(high));
	assert(!strcmp(pick(9), FIRST));
	set(1, V9, v9_outside, ARRAY_SIZE(v9_outside));
	assert(!strcmp(pick(9), FIRST));

	/* 5. A -v10 list is never sent to a protocol-9 firmware. */
	set(1, V10, high, ARRAY_SIZE(high));
	assert(!strcmp(pick(9), FIRST));

	/* 6. Protocol 10 as before: -v10 first, then a first list in its layout, else nothing. */
	set(0, FIRST, v9, ARRAY_SIZE(v9));
	set(1, V10, high, ARRAY_SIZE(high));
	assert(!strcmp(pick(10), V10));
	set(1, NULL, NULL, 0);
	set(0, FIRST, high, ARRAY_SIZE(high));
	assert(!strcmp(pick(10), FIRST));
	set(0, FIRST, v9, ARRAY_SIZE(v9));
	set(2, V9, v9, ARRAY_SIZE(v9));
	assert(pick(10) == NULL);

	printf("all 6 SIO boot-table list scenarios passed\n");
	return 0;
}
"""


def block(text, name):
    """The definition of name, from its first line to its closing brace or semicolon."""
    start = text.index(name)
    start = text.rindex("\n", 0, start) + 1
    end = text.index("\n}", start) + 2
    if text[end] == ";":
        end += 1
    return text[start:end] + "\n"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--mutation", choices=sorted(MUTATIONS))
    parser.add_argument("--out")
    args = parser.parse_args()

    source = SOURCE.read_text()
    if args.mutation:
        old, new = MUTATIONS[args.mutation]
        if source.count(old) != 1:
            print(f"mutation {args.mutation} did not match once")
            return 2
        source = source.replace(old, new)

    consts = [line for line in source.splitlines()
              if line.startswith(("#define SIO_T6030_PARAMS_MAX", "#define SIO_T6030_IOVA_LIMIT",
                                  "#define SIO_T6030_KEY_MAX"))]
    assert len(consts) == 3
    defs = "\n".join(consts) + "\n" + "".join(block(source, n) for n in (
        "struct sio_t6030_window {",
        "struct sio_table_size {",
        "static const struct sio_table_size sio_t6030_tables[]",
        "static const struct sio_table_size sio_v9_tables[]",
        "static int sio_t6030_check_params(",
    ))
    harness = (HARNESS.replace("/* DEFINITIONS */", defs)
               .replace("/* SELECTION */", block(source, "static const char *sio_dt_params_name(")))

    work = Path(args.out) if args.out else Path(tempfile.mkdtemp(prefix="sio-params-"))
    work.mkdir(parents=True, exist_ok=True)
    (work / "sio-params.c").write_text(harness)
    build = subprocess.run(["cc", "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                            "-Wno-unused-function", "-Wno-unused-const-variable",
                            "-fsanitize=address,undefined",
                            "-fno-sanitize-recover=all", str(work / "sio-params.c"),
                            "-o", str(work / "sio-params")], capture_output=True, text=True)
    if build.returncode:
        print(build.stdout + build.stderr)
        return build.returncode
    run = subprocess.run([str(work / "sio-params")], capture_output=True, text=True)
    print(run.stdout + run.stderr, end="")
    return run.returncode


if __name__ == "__main__":
    sys.exit(main())
