/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _EXT4_URING_H
#define _EXT4_URING_H

#include <linux/io_uring/cmd.h>
#include <linux/fs.h>
#include <uapi/linux/io_uring.h>

enum ext4_uring_cmd_op {
	EXT4_URING_CMD_READ = 0,
	EXT4_URING_CMD_WRITE = 1,
	EXT4_URING_CMD_READV = 2,
	EXT4_URING_CMD_WRITEV = 3,
	EXT4_URING_CMD_FSYNC = 4,
	EXT4_URING_CMD_FALLOCATE = 5,
	EXT4_URING_CMD_MAX = 6,
};

struct ext4_uring_cmd_rw {
	__u64 addr;
	__u64 len;
	__u64 flags;
	__u64 offset;
	__u64 reserved[2];
};

struct ext4_uring_cmd_fsync {
	__u64 fsync_flags;
	__u64 reserved[3];
};

struct ext4_uring_cmd_fallocate {
	__u64 mode;
	__u64 offset;
	__u64 len;
	__u64 reserved[2];
};

int ext4_uring_cmd(struct io_uring_cmd *cmd, unsigned int issue_flags);

#endif
