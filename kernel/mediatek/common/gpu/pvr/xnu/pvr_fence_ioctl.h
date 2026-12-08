#ifndef PVR_FENCE_IOCTL_H
#define PVR_FENCE_IOCTL_H

/* Linux sync_file UAPI used by the unmodified Android Vulkan provider. */
struct pvr_merge_data {
	char name[32];
	int32_t fd2, fence;
	uint32_t flags, pad;
};
struct pvr_legacy_merge_data {
	int32_t fd2;
	char name[32];
	int32_t fence;
};
_Static_assert(sizeof(struct pvr_merge_data) == 48, "sync_merge_data ABI");
_Static_assert(sizeof(struct pvr_legacy_merge_data) == 40, "legacy sync_merge_data ABI");

static int
pvr_fence_ioctl(void *first, unsigned long cmd, void *data)
{
	int fd2;
	int32_t *output;
	const char *label;
	if (cmd == _IOWR('>', 3, struct pvr_merge_data)) {
		struct pvr_merge_data *m = data;
		if (m->flags || m->pad) return EINVAL;
		fd2 = m->fd2;
		label = m->name;
		output = &m->fence;
	} else if (cmd == _IOWR('>', 1, struct pvr_legacy_merge_data)) {
		struct pvr_legacy_merge_data *m = data;
		fd2 = m->fd2;
		label = m->name;
		output = &m->fence;
	} else {
		return ENOTTY;
	}
	char name[33];
	memcpy(name, label, 32);
	name[32] = 0;
	return PVRXnuFenceMerge(first, fd2, name, output);
}

#endif /* PVR_FENCE_IOCTL_H */
