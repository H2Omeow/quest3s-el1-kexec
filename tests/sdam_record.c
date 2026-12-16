/* SPDX-License-Identifier: GPL-2.0-only */
/* Byte layout and error paths of the SDAM handoff breadcrumb. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define __nocfi
#define NSEC_PER_SEC 1000000000ULL
#define QUEST_SDAM_LEN 8
#define QUEST_SDAM_MAGIC 0x314b3351 /* "Q3K1" little endian */
#define QUEST_SDAM_MIN_OFF 0x45
#define module_param(name, type, perm)
#define MODULE_PARM_DESC(name, desc)
#define pr_err(...) (err_lines++)
#define pr_info(...) (info_lines++)

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef unsigned int uint;

struct device_node { const char *path; };
struct device { struct device *parent; struct device_node *of_node; };
struct platform_device { struct device dev; };
struct regmap { int unused; };

static char *sdam_node = "";
static uint sdam_offset;
static unsigned int err_lines, info_lines;

static struct device parent_dev;
static struct device_node sdam_dtnode = { .path = "/soc/spmi@c440000/sdam@7100" };
static struct platform_device sdam_pdev = {
	.dev = { .parent = &parent_dev, .of_node = &sdam_dtnode },
};
static struct regmap sdam_map;

static const char *looked_path;
static int node_missing, pdev_missing, map_missing, reg_result;
static int write_result, read_result;
static bool write_called, read_called;
static unsigned int last_reg, node_puts, device_puts;
static size_t write_len;
static u8 write_buf[16], read_back[16];
static u64 fake_ns = 1234ULL * NSEC_PER_SEC;

static struct device_node *of_find_node_by_path(const char *path)
{
	looked_path = path;
	return node_missing ? NULL : &sdam_dtnode;
}

static void of_node_put(struct device_node *np)
{
	assert(np == &sdam_dtnode);
	node_puts++;
}

static struct platform_device *of_find_device_by_node(struct device_node *np)
{
	assert(np == &sdam_dtnode);
	return pdev_missing ? NULL : &sdam_pdev;
}

static struct regmap *dev_get_regmap(struct device *dev, const char *name)
{
	assert(dev == &parent_dev);
	return map_missing ? NULL : &sdam_map;
}

static int of_property_read_u32(struct device_node *np, const char *prop, u32 *out)
{
	assert(np == &sdam_dtnode);
	if (reg_result)
		return reg_result;
	*out = 0x7000;
	return 0;
}

static int regmap_bulk_write(struct regmap *map, unsigned int reg,
			     const void *val, size_t len)
{
	assert(map == &sdam_map);
	assert(len <= sizeof(write_buf));
	write_called = true;
	last_reg = reg;
	write_len = len;
	memcpy(write_buf, val, len);
	return write_result;
}

static int regmap_bulk_read(struct regmap *map, unsigned int reg,
			    void *val, size_t len)
{
	assert(map == &sdam_map);
	assert(len <= sizeof(read_back));
	read_called = true;
	last_reg = reg;
	memcpy(val, read_back, len);
	return read_result;
}

static void put_device(struct device *dev)
{
	assert(dev == &sdam_pdev.dev);
	device_puts++;
}

static u64 ktime_get_boottime_ns(void) { return fake_ns; }

/* ACTUAL_FUNCTIONS */

static void clear_calls(void)
{
	err_lines = info_lines = 0;
	node_puts = device_puts = 0;
	write_called = read_called = false;
	write_result = read_result = 0;
	last_reg = 0;
	write_len = 0;
	memset(write_buf, 0, sizeof(write_buf));
}

int main(void)
{
	/* No node configured: the breadcrumb stays completely inert. */
	quest_sdam_stage(0x10);
	assert(!looked_path && !write_called && !read_called && !err_lines);

	sdam_node = "/soc/spmi@c440000/sdam@7100";
	/* The SDAM register window ends at 0x44; the driver rejects lower offsets. */
	clear_calls();
	sdam_offset = 0x44;
	quest_sdam_stage(0x10);
	assert(err_lines == 1 && !looked_path && !write_called);

	/* Stage 0x21: magic, stage, reserved byte, little-endian boottime seconds. */
	clear_calls();
	sdam_offset = 0x60;
	read_back[0] = 0x51; read_back[1] = 0x33; read_back[2] = 0x4b;
	read_back[3] = 0x31; read_back[4] = 0x21; read_back[5] = 0x00;
	read_back[6] = 0xd2; read_back[7] = 0x04;
	quest_sdam_stage(0x21);
	assert(write_called && read_called);
	assert(!strcmp(looked_path, "/soc/spmi@c440000/sdam@7100"));
	assert(last_reg == 0x7060 && write_len == 8);
	assert(!memcmp(write_buf, read_back, sizeof(write_buf)));
	assert(write_buf[4] == 0x21 && write_buf[5] == 0x00);
	assert(write_buf[6] == 0xd2 && write_buf[7] == 0x04); /* 1234 s */
	assert(info_lines == 1 && !err_lines);
	/* Write and readback each resolve the node, device and reference. */
	assert(node_puts == 2 && device_puts == 2);

	/* A missing DT node, device or parent regmap each fail before any write. */
	clear_calls();
	node_missing = 1;
	quest_sdam_stage(0x10);
	assert(err_lines == 1 && !write_called && !read_called && node_puts == 0);
	node_missing = 0;

	clear_calls();
	pdev_missing = 1;
	quest_sdam_stage(0x10);
	assert(err_lines == 1 && !write_called && node_puts == 1 && device_puts == 0);
	pdev_missing = 0;

	clear_calls();
	map_missing = 1;
	quest_sdam_stage(0x10);
	assert(err_lines == 1 && !write_called && device_puts == 1);
	map_missing = 0;

	/* `reg` is required to translate the SDAM offset into the parent window. */
	clear_calls();
	reg_result = -EINVAL;
	quest_sdam_stage(0x10);
	assert(err_lines == 1 && !write_called && device_puts == 1);
	reg_result = 0;

	/* A failed write never reports a readback result. */
	clear_calls();
	write_result = -EIO;
	quest_sdam_stage(0x10);
	assert(err_lines == 1 && write_called && !read_called && device_puts == 1);

	/* A landed write with a mismatched readback is still reported, not hidden. */
	clear_calls();
	memset(read_back, 0xff, sizeof(read_back));
	quest_sdam_stage(0x21);
	assert(info_lines == 1 && !err_lines && write_called && read_called);

	puts("sdam_record: 8 breadcrumb layout/error scenarios passed");
	return 0;
}
