/*
 * MT6855 (devonn) modem: the ccci_fs file server, in the kernel (Android: vendor/bin/ccci_fsd on /dev/ccci_fs).
 *
 * The MD keeps its NVRAM (calibration, IMEI, core and data LIDs) as files on the AP and reads/writes them over CCCI
 * channels 14/15 with a small RPC-style protocol: request = op (0x10xx), block count, blocks {u32 len, data, 4-byte
 * aligned}; reply = op | 0xFFFF0000, block count, blocks. Paths are UTF-16 "D:\dir\file" with these drives (stock
 * ccci_fsd's table): Z: nvdata/md, X: protect_f/md (protect1), Y: protect_s/md (protect2), V: nvdata/md_cmn,
 * S: nvcfg (the MD asks S:\mdota), W: firmware, U: mdlpm, T: vendor/etc/mdota, R: vendor/etc/md, Q: data/vendor_de/md.
 *
 * Here the base of Z/X/Y/V/S is the phone's own ext4 partitions, read directly from the UFS (mtk_ufs_read_part) by a
 * small read-only ext4 reader (extents or block maps, linear directory scan; no journal replay). Everything the MD
 * writes, creates, deletes or renames goes to an overlay in kernel memory on top of it (copy-up on first write,
 * whiteouts for deletes), so the partitions are never written; the overlay lasts until reboot. W/U/T/R/Q have no base
 * (empty directories that take writes).
 *
 * Reply shapes and semantics follow the stock ccci_fsd (devonn vendor, ARM32, checked by disassembly where it mattered:
 * FS_CCCI_Open flags, FindFirst's matching and entry, GetDiskInfo) and the public reverse-engineered server
 * MT6895-Mainline/mtk-ccci-userspace (mdinit.py, GPL; reference only, this is written from scratch).
 *
 * Interface: ccci_fs_request() turns one reassembled request into one logical reply (the caller fragments it);
 * ccci_fs_link() is the USB link's "md fs ..." (ls/stat/cat/vol, read only, works without the MD).
 */
#if defined(ARM64_BOARD_CONFIG_MT6781) || defined(CCCI_FS_HOST)
#ifdef CCCI_FS_HOST
#include "ccci_fs_host.h"
#else
#include <stdbool.h>
#include <stdint.h>
#include <sys/param.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <kern/clock.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/vnode.h>
#include <sys/vnode_internal.h>
#include <sys/fcntl.h>
#include <sys/uio.h>

extern int mapple_kern_rename(const char *from, const char *to);        /* bsd/vfs/vfs_syscalls.c */
extern int mapple_kern_mkdir(const char *path, int mode);
extern int mtk_ufs_read_part(const char *name, uint64_t off, void *buf, uint32_t len, uint64_t *sizep);

static LCK_GRP_DECLARE(fs_grp, "mp_mdfs");
static LCK_MTX_DECLARE(fs_lock, &fs_grp);
#define FS_LOCK()       lck_mtx_lock(&fs_lock)
#define FS_UNLOCK()     lck_mtx_unlock(&fs_lock)

static void *
fs_alloc(size_t n)
{
	return kalloc_data(n, Z_WAITOK | Z_ZERO);
}

static void
fs_free(void *p, size_t n)
{
	if (p) {
		kfree_data(p, n);
	}
}

static int
part_read(const char *part, uint64_t off, void *buf, uint32_t len, uint64_t *sizep)
{
	return mtk_ufs_read_part(part, off, buf, len, sizep);
}

static uint32_t
now_secs(void)
{
	clock_sec_t s;
	clock_usec_t us;
	clock_get_calendar_microtime(&s, &us);
	return (uint32_t)s;
}

/* a whole file of the iOS root into memory (fs_free(*bufp, *lenp)); ENOENT before the root is mounted */
static int
file_load(const char *path, uint8_t **bufp, uint32_t *lenp, uint32_t max)
{
	vfs_context_t ctx = vfs_context_kernel();
	vnode_t vp = NULLVP;
	*bufp = NULL;
	*lenp = 0;
	if (rootvnode == NULLVP) {
		return ENOENT;
	}
	int e = vnode_open(path, FREAD, 0, 0, &vp, ctx);
	if (e) {
		return e;
	}
	struct vnode_attr va;
	VATTR_INIT(&va);
	VATTR_WANTED(&va, va_data_size);
	if (vnode_vtype(vp) != VREG || vnode_getattr(vp, &va, ctx) != 0 || va.va_data_size > max) {
		vnode_close(vp, FREAD, ctx);
		return EFBIG;
	}
	uint32_t len = (uint32_t)va.va_data_size;
	uint8_t *buf = len ? fs_alloc(len) : NULL;
	int resid = 0;
	if (len && !buf) {
		e = ENOMEM;
	} else if (len) {
		e = vn_rdwr(UIO_READ, vp, (caddr_t)buf, (int)len, 0, UIO_SYSSPACE, IO_NOAUTH, vfs_context_ucred(ctx), &resid,
		    vfs_context_proc(ctx));
		if (!e && resid) {
			e = EIO;
		}
	}
	vnode_close(vp, FREAD, ctx);
	if (e) {
		fs_free(buf, len);
		return e;
	}
	*bufp = buf;
	*lenp = len;
	return 0;
}

/* write PATH.new, fsync, rename over PATH (parents created) */
static int
file_save(const char *path, const uint8_t *buf, uint32_t len)
{
	vfs_context_t ctx = vfs_context_kernel();
	vnode_t vp = NULLVP;
	char tmp[256], dir[256];
	if (rootvnode == NULLVP) {
		return ENOENT;
	}
	snprintf(tmp, sizeof(tmp), "%s.new", path);
	int e = vnode_open(tmp, O_CREAT | O_TRUNC | FWRITE | O_NOFOLLOW, 0600, VNODE_LOOKUP_NOFOLLOW, &vp, ctx);
	if (e == ENOENT) {
		strlcpy(dir, path, sizeof(dir));
		for (char *p = dir + 1; *p; p++) {
			if (*p == '/') {
				*p = 0;
				(void)mapple_kern_mkdir(dir, 0755);
				*p = '/';
			}
		}
		e = vnode_open(tmp, O_CREAT | O_TRUNC | FWRITE | O_NOFOLLOW, 0600, VNODE_LOOKUP_NOFOLLOW, &vp, ctx);
	}
	if (e) {
		return e;
	}
	int resid = 0;
	e = vn_rdwr(UIO_WRITE, vp, (caddr_t)(uintptr_t)buf, (int)len, 0, UIO_SYSSPACE, IO_NOAUTH | IO_SYNC,
	    vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));
	if (!e && resid) {
		e = EIO;
	}
	if (!e) {
		e = VNOP_FSYNC(vp, MNT_WAIT, ctx);
	}
	vnode_close(vp, FWRITE, ctx);
	if (!e) {
		e = mapple_kern_rename(tmp, path);
	}
	return e;
}
#endif

int ccci_fs_request(const uint8_t *req, uint32_t len, uint8_t **reply, uint32_t *rlen);
void ccci_fs_reset(void);
void ccci_fs_link(const char *args, char *out, size_t outLen);
void ccci_fs_summary(void);
void ccci_fs_tick(void);

/* the iOS root: the modem's writes survive reboots here; R:/T: come from the staged vendor tree */
#define MDFS_DIR        "/private/var/mobile/Library/mdfs"
#define MDFS_OVERLAY    MDFS_DIR "/overlay.bin"
#define MDFS_SEED       MDFS_DIR "/vendor-md.tar"

/* FS error codes (the MD's fs_errcode.h, as stock ccci_fsd's errno mapper sends them) */
#define FS_NO_ERROR             0
#define FS_PARAM_ERROR          (-2)
#define FS_TOO_MANY_FILES       (-5)
#define FS_NO_MORE_FILES        (-6)
#define FS_FILE_NOT_FOUND       (-9)
#define FS_INVALID_FILE_HANDLE  (-10)
#define FS_ACCESS_DENIED        (-16)
#define FS_GENERAL_FAILURE      (-18)   /* stock: every other errno (EEXIST, EISDIR, ENOTEMPTY, ENOSPC ...) */
#define FS_PATH_NOT_FOUND       (-19)

/* open flags */
#define FS_READ_ONLY            0x100
#define FS_CREATE               0x10000
#define FS_CREATE_ALWAYS        0x20000

/* attributes */
#define FS_ATTR_READ_ONLY       0x01
#define FS_ATTR_DIR             0x10

#define KEY_MAX                 320
#define MAX_HANDLE              128
#define REPLY_MAX               (1u << 20)
#define OVL_FILE_MAX            (16u << 20)
#define OVL_TOTAL_MAX           (96u << 20)

static uint32_t fs_verbose = 1;         /* boot-arg mp_mdfs: 0 errors only, 1 + path ops, 2 + data ops */
static uint32_t n_req, n_err, n_ops[0x30];

#define LOG(...)        printf("MD: FS " __VA_ARGS__)

/* ======================================================================================== ext4, read only */

struct vol {
	const char *part;
	int state;                      /* 0 untried, 1 ok, -1 unusable */
	uint32_t bs;
	uint32_t ipg, isz, dsz, ngroups;
	uint32_t first_data;
	uint64_t blocks, free_blocks;
	uint32_t incompat;
	uint64_t *itab;                 /* inode table block per group */
	uint32_t journal_ino;
	struct jent *jmap;              /* journal replay: fs block -> the newest committed copy in the journal */
	uint32_t jcap, jcount;
};

struct jent {
	uint64_t blk;                   /* fs block (0: free slot; block 0 is never journaled for us) */
	uint64_t src;                   /* partition block holding its newest committed copy */
	bool escaped;                   /* the copy's first word was the journal magic */
};

static bool
jmap_get(const struct vol *v, uint64_t blk, uint64_t *src, bool *esc)
{
	if (!v->jcount || blk == 0) {
		return false;
	}
	for (uint32_t i = (uint32_t)(blk * 2654435761u) & (v->jcap - 1);; i = (i + 1) & (v->jcap - 1)) {
		if (v->jmap[i].blk == 0) {
			return false;
		}
		if (v->jmap[i].blk == blk) {
			*src = v->jmap[i].src;
			*esc = v->jmap[i].escaped;
			return true;
		}
	}
}

static void
jmap_put(struct vol *v, uint64_t blk, uint64_t src, bool esc)
{
	uint32_t i = (uint32_t)(blk * 2654435761u) & (v->jcap - 1);
	while (v->jmap[i].blk != 0 && v->jmap[i].blk != blk) {
		i = (i + 1) & (v->jcap - 1);
	}
	if (v->jmap[i].blk == 0) {
		v->jcount++;
	}
	v->jmap[i].blk = blk;
	v->jmap[i].src = src;
	v->jmap[i].escaped = esc;
}

/* one fs block, or its replayed journal copy */
static int
read_block(struct vol *v, uint64_t blk, uint8_t *dst)
{
	uint64_t src = blk;
	bool esc = false;
	(void)jmap_get(v, blk, &src, &esc);
	int e = part_read(v->part, src * v->bs, dst, v->bs, NULL);
	if (!e && esc) {
		dst[0] = 0xc0;
		dst[1] = 0x3b;
		dst[2] = 0x39;
		dst[3] = 0x98;
	}
	return e;
}

enum { V_NVDATA, V_PROT1, V_PROT2, V_NVCFG, NVOL };
static struct vol vols[NVOL] = {
	{ .part = "nvdata" }, { .part = "protect1" }, { .part = "protect2" }, { .part = "nvcfg" },
};

struct drive {
	char letter;
	int vol;                        /* -1: no base */
	const char *sub;                /* directory in the volume */
	uint32_t root;                  /* its inode, 0 unknown/absent */
	bool tried;
};
static struct drive drives[] = {
#define DRV(l, v, s) { .letter = l, .vol = v, .sub = s, .root = 0, .tried = false }
	DRV('Z', V_NVDATA, "md"), DRV('X', V_PROT1, "md"), DRV('Y', V_PROT2, "md"), DRV('V', V_NVDATA, "md_cmn"),
	DRV('S', V_NVCFG, ""), DRV('W', -1, ""), DRV('U', -1, ""), DRV('T', -1, ""), DRV('R', -1, ""), DRV('Q', -1, ""),
#undef DRV
};
#define NDRIVE (sizeof(drives) / sizeof(drives[0]))

static inline uint16_t
le16(const uint8_t *p)
{
	return (uint16_t)(p[0] | p[1] << 8);
}

static inline uint32_t
le32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static inline void
put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

/* metadata block cache (directories, extent nodes, inode tables); file data is read around it */
#define BC_N    64
static struct {
	int vol;
	uint64_t blk;
	uint32_t age;
	uint8_t *data;
} bc[BC_N];
static uint32_t bc_clock;

static const uint8_t *
vblock(struct vol *v, uint64_t blk)
{
	int vi = (int)(v - vols), victim = 0;
	for (int i = 0; i < BC_N; i++) {
		if (bc[i].data && bc[i].vol == vi && bc[i].blk == blk) {
			bc[i].age = ++bc_clock;
			return bc[i].data;
		}
		if (!bc[i].data || bc[i].age < bc[victim].age) {
			victim = i;
		}
	}
	if (blk >= v->blocks) {
		return NULL;
	}
	if (!bc[victim].data) {
		bc[victim].data = fs_alloc(4096);
		if (!bc[victim].data) {
			return NULL;
		}
	}
	bc[victim].vol = -1;
	if (read_block(v, blk, bc[victim].data) != 0) {
		return NULL;
	}
	bc[victim].vol = vi;
	bc[victim].blk = blk;
	bc[victim].age = ++bc_clock;
	return bc[victim].data;
}

#define INCOMPAT_FILETYPE       0x2
#define INCOMPAT_RECOVER        0x4
#define INCOMPAT_META_BG        0x10
#define INCOMPAT_EXTENTS        0x40
#define INCOMPAT_64BIT          0x80
#define INCOMPAT_INLINE         0x8000
#define INCOMPAT_OK             (0x2 | 0x4 | 0x40 | 0x80 | 0x200 | 0x2000 | 0x8000)

static void journal_replay(struct vol *v);
static bool read_gdt(struct vol *v, bool cached);

static bool
vol_open(struct vol *v)
{
	uint8_t sb[1024];
	uint64_t psize = 0;

	if (v->state) {
		return v->state > 0;
	}
	v->state = -1;
	int e = part_read(v->part, 1024, sb, sizeof(sb), &psize);
	if (e) {
		LOG("vol %s: partition not readable (%d)\n", v->part, e);
		return false;
	}
	if (le16(sb + 0x38) != 0xEF53) {
		LOG("vol %s: no ext4 superblock (magic %04x)\n", v->part, le16(sb + 0x38));
		return false;
	}
	uint32_t log_bs = le32(sb + 0x18);
	v->incompat = le32(sb + 0x60);
	v->bs = 1024u << log_bs;
	v->first_data = le32(sb + 0x14);
	v->ipg = le32(sb + 0x28);
	v->isz = le32(sb + 0x4c) >= 1 ? le16(sb + 0x58) : 128;
	v->blocks = le32(sb + 0x04) | ((v->incompat & INCOMPAT_64BIT) ? (uint64_t)le32(sb + 0x150) << 32 : 0);
	v->free_blocks = le32(sb + 0x0c);
	v->dsz = (v->incompat & INCOMPAT_64BIT) ? le16(sb + 0xfe) : 32;
	uint32_t bpg = le32(sb + 0x20);
	if (log_bs > 2 || v->ipg == 0 || bpg == 0 || v->isz < 128 || v->dsz < 32 || v->blocks * v->bs > psize) {
		LOG("vol %s: unsupported geometry (bs %u ipg %u bpg %u isz %u dsz %u blocks %llu, partition %llu)\n",
		    v->part, v->bs, v->ipg, bpg, v->isz, v->dsz, v->blocks, psize);
		return false;
	}
	if ((v->incompat & ~INCOMPAT_OK) || (v->incompat & INCOMPAT_META_BG)) {
		LOG("vol %s: unsupported ext4 features 0x%x\n", v->part, v->incompat);
		return false;
	}
	v->ngroups = (uint32_t)((v->blocks - v->first_data + bpg - 1) / bpg);
	v->itab = fs_alloc(v->ngroups * sizeof(uint64_t));
	if (!v->itab) {
		return false;
	}
	if (!read_gdt(v, false)) {
		return false;
	}
	v->state = 1;
	if (le32(sb + 0x5c) & 0x4) {            /* has_journal */
		v->journal_ino = le32(sb + 0xe0);
		journal_replay(v);
		if (v->jcount && !read_gdt(v, true)) {
			return false;
		}
	}
	LOG("vol %s: ext4, %u-byte blocks, %llu blocks (%llu free), %u groups, inode size %u, features 0x%x%s\n",
	    v->part, v->bs, v->blocks, v->free_blocks, v->ngroups, v->isz, v->incompat,
	    (v->incompat & INCOMPAT_RECOVER) ? " (journal needs recovery: replayed in memory)" : "");
	return true;
}

static bool
read_gdt(struct vol *v, bool cached)
{
	uint64_t gdt = (uint64_t)(v->first_data + 1) * v->bs;
	for (uint32_t g = 0; g < v->ngroups; g++) {
		uint64_t off = gdt + (uint64_t)g * v->dsz;
		uint8_t d[64];
		if (cached) {
			const uint8_t *b = vblock(v, off / v->bs);
			if (!b) {
				return false;
			}
			memcpy(d, b + off % v->bs, MIN(v->dsz, 64u));
		} else if (part_read(v->part, off, d, MIN(v->dsz, 64u), NULL) != 0) {
			LOG("vol %s: group descriptor %u unreadable\n", v->part, g);
			return false;
		}
		v->itab[g] = le32(d + 8) | (v->dsz >= 64 ? (uint64_t)le32(d + 0x28) << 32 : 0);
	}
	return true;
}

struct ino {
	uint32_t num;
	uint16_t mode;
	uint32_t flags;
	uint64_t size;
	uint32_t atime, ctime, mtime;
	uint8_t blk[60];
};

#define S_IFMT_ 0xF000
#define S_DIR_  0x4000
#define S_REG_  0x8000
#define EXT4_EXTENTS_FL 0x80000
#define EXT4_INLINE_FL  0x10000000

static int
ino_get(struct vol *v, uint32_t num, struct ino *in)
{
	if (num == 0 || (num - 1) / v->ipg >= v->ngroups) {
		return EINVAL;
	}
	uint32_t g = (num - 1) / v->ipg, idx = (num - 1) % v->ipg;
	uint64_t off = (uint64_t)idx * v->isz;
	const uint8_t *b = vblock(v, v->itab[g] + off / v->bs);
	if (!b) {
		return EIO;
	}
	const uint8_t *p = b + off % v->bs;
	in->num = num;
	in->mode = le16(p);
	in->size = le32(p + 4) | (uint64_t)le32(p + 0x6c) << 32;
	in->atime = le32(p + 8);
	in->ctime = le32(p + 0xc);
	in->mtime = le32(p + 0x10);
	in->flags = le32(p + 0x20);
	memcpy(in->blk, p + 0x28, 60);
	return 0;
}

/* logical block -> physical (0: hole) and how many blocks from there are contiguous (or a hole) */
static int
bmap(struct vol *v, const struct ino *in, uint64_t lblk, uint64_t *pblk, uint64_t *run)
{
	*pblk = 0;
	*run = 1;
	if (in->flags & EXT4_INLINE_FL) {
		return ENOTSUP;
	}
	if (in->flags & EXT4_EXTENTS_FL) {
		const uint8_t *n = in->blk;
		for (int level = 0; level < 8; level++) {
			if (le16(n) != 0xF30A) {
				return EIO;
			}
			uint16_t cnt = le16(n + 2), depth = le16(n + 6);
			uint32_t room = n == in->blk ? 4 : (v->bs - 12) / 12;
			if (cnt > room) {
				return EIO;
			}
			if (depth == 0) {
				uint64_t next = UINT64_MAX;
				for (uint16_t i = 0; i < cnt; i++) {
					const uint8_t *e = n + 12 + 12 * i;
					uint32_t eb = le32(e);
					uint32_t len = le16(e + 4);
					bool uninit = len > 32768;
					if (uninit) {
						len -= 32768;
					}
					if (lblk >= eb && lblk < (uint64_t)eb + len) {
						*run = eb + len - lblk;
						if (!uninit) {
							*pblk = ((uint64_t)le16(e + 6) << 32 | le32(e + 8)) + (lblk - eb);
						}
						return 0;
					}
					if (eb > lblk && eb < next) {
						next = eb;
					}
				}
				*run = next == UINT64_MAX ? 1 : next - lblk;
				return 0;
			}
			int pick = -1;
			for (uint16_t i = 0; i < cnt; i++) {
				if (le32(n + 12 + 12 * i) <= lblk) {
					pick = i;
				}
			}
			if (pick < 0) {
				return 0;               /* before the first extent: a hole */
			}
			const uint8_t *ix = n + 12 + 12 * pick;
			uint64_t child = (uint64_t)le16(ix + 8) << 32 | le32(ix + 4);
			const uint8_t *cb = vblock(v, child);
			if (!cb) {
				return EIO;
			}
			n = cb;         /* used up before the next vblock() */
		}
		return EIO;
	}
	/* block map: 12 direct, then single/double/triple indirect */
	uint32_t per = v->bs / 4;
	if (lblk < 12) {
		*pblk = le32(in->blk + 4 * lblk);
		return 0;
	}
	lblk -= 12;
	uint32_t idx[3];
	int levels;
	uint32_t root;
	if (lblk < per) {
		levels = 1;
		root = le32(in->blk + 48);
		idx[0] = (uint32_t)lblk;
	} else if ((lblk -= per) < (uint64_t)per * per) {
		levels = 2;
		root = le32(in->blk + 52);
		idx[0] = (uint32_t)(lblk / per);
		idx[1] = (uint32_t)(lblk % per);
	} else {
		lblk -= (uint64_t)per * per;
		levels = 3;
		root = le32(in->blk + 56);
		idx[0] = (uint32_t)(lblk / per / per);
		idx[1] = (uint32_t)(lblk / per % per);
		idx[2] = (uint32_t)(lblk % per);
	}
	uint64_t b = root;
	for (int l = 0; l < levels && b; l++) {
		const uint8_t *ib = vblock(v, b);
		if (!ib) {
			return EIO;
		}
		b = le32(ib + 4 * idx[l]);
	}
	*pblk = b;
	return 0;
}

/*
 * jbd2 replay, read only (fs/jbd2/recovery.c's three passes): find the committed transactions from s_start, collect
 * their revokes, then map every journaled block to its newest committed copy that no later revoke cancels. Reads go
 * through that map (read_block), so the newest NVRAM writes Android left only in the journal are seen; the
 * partition is not written.
 */
static inline uint32_t
be32p(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

#define JBD2_MAGIC      0xC03B3998u
#define JBD2_DESC       1
#define JBD2_COMMIT     2
#define JBD2_SB_V1      3
#define JBD2_SB_V2      4
#define JBD2_REVOKE     5
#define JF_ESCAPE       1
#define JF_SAME_UUID    2
#define JF_LAST_TAG     8

struct jctx {
	struct vol *v;
	struct ino jin;
	uint32_t first, maxlen, tagsz, incompat;
	bool csum;
	uint8_t *blk;
	/* revokes: block -> newest revoking sequence */
	uint64_t *rv_blk;
	uint32_t *rv_seq;
	uint32_t rv_n, rv_cap;
};

static int
jread(struct jctx *j, uint32_t lblk, uint64_t *phys)
{
	uint64_t pb, run;
	if (bmap(j->v, &j->jin, lblk, &pb, &run) != 0 || pb == 0) {
		return EIO;
	}
	if (phys) {
		*phys = pb;
	}
	return part_read(j->v->part, pb * j->v->bs, j->blk, j->v->bs, NULL);
}

static uint32_t
jnext(const struct jctx *j, uint32_t pos, uint32_t n)
{
	pos += n;
	while (pos >= j->maxlen) {
		pos -= j->maxlen - j->first;
	}
	return pos;
}

/* walk the tags of the descriptor in j->blk; fn(ctx, fsblk, flags, index) */
typedef void (*tag_fn)(struct jctx *j, uint64_t fsblk, uint32_t flags, uint32_t idx, uint32_t pos, uint32_t seq);

static uint32_t
jtags(struct jctx *j, tag_fn fn, uint32_t pos, uint32_t seq)
{
	uint32_t off = 12, end = j->v->bs - (j->csum ? 4 : 0), n = 0;
	while (off + j->tagsz <= end) {
		const uint8_t *t = j->blk + off;
		uint64_t b = be32p(t);
		uint32_t flags;
		if (j->incompat & 0x10) {               /* CSUM_V3: tag3 */
			flags = be32p(t + 4);
			if (j->incompat & 0x2) {
				b |= (uint64_t)be32p(t + 8) << 32;
			}
		} else {
			flags = (uint32_t)t[6] << 8 | t[7];
			if (j->incompat & 0x2) {
				b |= (uint64_t)be32p(t + 8) << 32;
			}
		}
		if (fn) {
			fn(j, b, flags, n, pos, seq);
		}
		n++;
		off += j->tagsz + ((flags & JF_SAME_UUID) ? 0 : 16);
		if (flags & JF_LAST_TAG) {
			break;
		}
	}
	return n;
}

static bool
revoked(const struct jctx *j, uint64_t b, uint32_t seq)
{
	for (uint32_t i = 0; i < j->rv_n; i++) {
		if (j->rv_blk[i] == b && (int32_t)(j->rv_seq[i] - seq) >= 0) {
			return true;
		}
	}
	return false;
}

static void
replay_tag(struct jctx *j, uint64_t fsblk, uint32_t flags, uint32_t idx, uint32_t pos, uint32_t seq)
{
	if (fsblk == 0 || fsblk >= j->v->blocks || revoked(j, fsblk, seq)) {
		return;
	}
	uint64_t pb, run;
	if (bmap(j->v, &j->jin, jnext(j, pos, 1 + idx), &pb, &run) != 0 || pb == 0) {
		return;
	}
	jmap_put(j->v, fsblk, pb, (flags & JF_ESCAPE) != 0);
}

static void
journal_replay(struct vol *v)
{
	struct jctx j;
	memset(&j, 0, sizeof(j));
	j.v = v;
	if (v->journal_ino == 0 || ino_get(v, v->journal_ino, &j.jin) != 0) {
		return;
	}
	j.blk = fs_alloc(v->bs);
	if (!j.blk) {
		return;
	}
	if (jread(&j, 0, NULL) != 0 || be32p(j.blk) != JBD2_MAGIC ||
	    (be32p(j.blk + 4) != JBD2_SB_V1 && be32p(j.blk + 4) != JBD2_SB_V2) || be32p(j.blk + 12) != v->bs) {
		LOG("vol %s: journal inode %u has no usable jbd2 superblock\n", v->part, v->journal_ino);
		goto out;
	}
	j.maxlen = be32p(j.blk + 16);
	j.first = be32p(j.blk + 20);
	uint32_t seq0 = be32p(j.blk + 24), start = be32p(j.blk + 28);
	j.incompat = be32p(j.blk + 4) == JBD2_SB_V2 ? be32p(j.blk + 40) : 0;
	j.csum = (j.incompat & (0x8 | 0x10)) != 0;
	j.tagsz = (j.incompat & 0x10) ? 16 : 8 + ((j.incompat & 0x2) ? 4 : 0);
	if (start == 0) {
		goto out;                               /* clean */
	}
	if (j.first == 0 || j.first >= j.maxlen || start < j.first || start >= j.maxlen) {
		LOG("vol %s: journal geometry odd (first %u maxlen %u start %u): not replayed\n", v->part, j.first, j.maxlen,
		    start);
		goto out;
	}
	/* pass 1: the end of the log (last committed transaction), and how many tags/revokes it holds */
	uint32_t pos = start, seq = seq0, ntags = 0, nrev = 0, pend_tags = 0, pend_rev = 0, steps = 0;
	int32_t last = -1;
	while (steps++ < j.maxlen && jread(&j, pos, NULL) == 0 && be32p(j.blk) == JBD2_MAGIC && be32p(j.blk + 8) == seq) {
		uint32_t type = be32p(j.blk + 4);
		if (type == JBD2_DESC) {
			uint32_t n = jtags(&j, NULL, pos, seq);
			pend_tags += n;
			pos = jnext(&j, pos, 1 + n);
		} else if (type == JBD2_COMMIT) {
			ntags += pend_tags;
			nrev += pend_rev;
			pend_tags = pend_rev = 0;
			last = (int32_t)seq;
			seq++;
			pos = jnext(&j, pos, 1);
		} else if (type == JBD2_REVOKE) {
			pend_rev += (be32p(j.blk + 12) - 16) / ((j.incompat & 0x2) ? 8 : 4);
			pos = jnext(&j, pos, 1);
		} else {
			break;
		}
	}
	if (last < 0) {
		LOG("vol %s: journal from %u (seq %u): no committed transaction\n", v->part, start, seq0);
		goto out;
	}
	uint32_t end_seq = (uint32_t)last;
	/* pass 2: revokes of the committed transactions */
	j.rv_cap = nrev ? nrev : 1;
	j.rv_blk = fs_alloc(j.rv_cap * sizeof(uint64_t));
	j.rv_seq = fs_alloc(j.rv_cap * sizeof(uint32_t));
	if (!j.rv_blk || !j.rv_seq) {
		goto out;
	}
	pos = start;
	for (seq = seq0; (int32_t)(end_seq - seq) >= 0;) {
		if (jread(&j, pos, NULL) != 0) {
			goto out;
		}
		uint32_t type = be32p(j.blk + 4);
		if (type == JBD2_DESC) {
			pos = jnext(&j, pos, 1 + jtags(&j, NULL, pos, seq));
			continue;
		}
		if (type == JBD2_REVOKE) {
			uint32_t used = be32p(j.blk + 12), rsz = (j.incompat & 0x2) ? 8 : 4;
			for (uint32_t o = 16; o + rsz <= used && o + rsz <= v->bs && j.rv_n < j.rv_cap; o += rsz) {
				uint64_t b = rsz == 8 ? (uint64_t)be32p(j.blk + o) << 32 | be32p(j.blk + o + 4) : be32p(j.blk + o);
				j.rv_blk[j.rv_n] = b;
				j.rv_seq[j.rv_n++] = seq;
			}
		} else if (type == JBD2_COMMIT) {
			seq++;
		}
		pos = jnext(&j, pos, 1);
	}
	/* pass 3: the block map, newest copy wins */
	uint32_t cap = 16;
	while (cap < ntags * 2) {
		cap <<= 1;
	}
	v->jmap = fs_alloc(cap * sizeof(struct jent));
	if (!v->jmap) {
		goto out;
	}
	v->jcap = cap;
	pos = start;
	for (seq = seq0; (int32_t)(end_seq - seq) >= 0;) {
		if (jread(&j, pos, NULL) != 0) {
			break;
		}
		uint32_t type = be32p(j.blk + 4);
		if (type == JBD2_DESC) {
			pos = jnext(&j, pos, 1 + jtags(&j, replay_tag, pos, seq));
			continue;
		}
		if (type == JBD2_COMMIT) {
			seq++;
		}
		pos = jnext(&j, pos, 1);
	}
	LOG("vol %s: journal replayed in memory: transactions %u..%u, %u blocks, %u revokes\n", v->part, seq0, end_seq,
	    v->jcount, j.rv_n);
	/* the block cache may hold pre-replay copies */
	for (int i = 0; i < BC_N; i++) {
		if (bc[i].vol == (int)(v - vols)) {
			bc[i].vol = -1;
		}
	}
out:
	fs_free(j.blk, v->bs);
	fs_free(j.rv_blk, j.rv_cap * sizeof(uint64_t));
	fs_free(j.rv_seq, j.rv_cap * sizeof(uint32_t));
}

/* len bytes at off of a regular file; returns the count read (short at EOF) or -errno */
static int64_t
ext_read(struct vol *v, const struct ino *in, uint64_t off, uint8_t *dst, uint32_t len)
{
	if (off >= in->size) {
		return 0;
	}
	if (len > in->size - off) {
		len = (uint32_t)(in->size - off);
	}
	uint32_t done = 0;
	while (done < len) {
		uint64_t pos = off + done, pblk, run;
		uint32_t inner = (uint32_t)(pos % v->bs);
		int e = bmap(v, in, pos / v->bs, &pblk, &run);
		if (e) {
			return -e;
		}
		if (v->jcount && pblk) {
			run = 1;                /* blocks may have newer copies in the journal: one at a time */
			uint64_t src;
			bool esc;
			if (jmap_get(v, pblk, &src, &esc)) {
				uint32_t n = MIN(len - done, v->bs - inner);
				const uint8_t *b = vblock(v, pblk);
				if (!b) {
					return -EIO;
				}
				memcpy(dst + done, b + inner, n);
				done += n;
				continue;
			}
		}
		uint64_t span = run * v->bs - inner;
		uint32_t n = (uint32_t)MIN((uint64_t)(len - done), MIN(span, (uint64_t)(1u << 20)));
		if (pblk == 0) {
			memset(dst + done, 0, n);
		} else if (pblk + run > v->blocks) {
			return -EIO;
		} else if ((e = part_read(v->part, pblk * v->bs + inner, dst + done, n, NULL)) != 0) {
			return -e;
		}
		done += n;
	}
	return done;
}

/* every entry of a directory (also "." and ".."); fn returns nonzero to stop */
typedef int (*dir_fn)(void *ctx, const char *name, uint32_t nlen, uint32_t ino);
static uint8_t dirbuf[4096];

static int
dir_iter(struct vol *v, const struct ino *dir, dir_fn fn, void *ctx)
{
	if ((dir->mode & S_IFMT_) != S_DIR_) {
		return ENOTDIR;
	}
	uint64_t nblk = (dir->size + v->bs - 1) / v->bs;
	for (uint64_t lb = 0; lb < nblk; lb++) {
		uint64_t pblk, run;
		int e = bmap(v, dir, lb, &pblk, &run);
		if (e) {
			return e;
		}
		if (pblk == 0) {
			continue;
		}
		const uint8_t *b = vblock(v, pblk);
		if (!b) {
			return EIO;
		}
		memcpy(dirbuf, b, v->bs);
		for (uint32_t p = 0; p + 8 <= v->bs;) {
			uint32_t dino = le32(dirbuf + p);
			uint16_t rl = le16(dirbuf + p + 4);
			uint32_t nl = (v->incompat & INCOMPAT_FILETYPE) ? dirbuf[p + 6] : le16(dirbuf + p + 6);
			if (rl < 8 || p + rl > v->bs || 8 + nl > rl) {
				break;
			}
			if (dino != 0 && nl > 0) {
				char name[256];
				memcpy(name, dirbuf + p + 8, nl);
				name[nl] = 0;
				if (fn(ctx, name, nl, dino)) {
					return 0;
				}
			}
			p += rl;
		}
	}
	return 0;
}

struct find_ctx {
	const char *want;
	uint32_t wlen;
	uint32_t ino;
};

static int
find_fn(void *c, const char *name, uint32_t nlen, uint32_t ino)
{
	struct find_ctx *f = c;
	if (nlen == f->wlen && memcmp(name, f->want, nlen) == 0) {
		f->ino = ino;
		return 1;
	}
	return 0;
}

static uint32_t
dir_lookup(struct vol *v, uint32_t dino, const char *name, uint32_t nlen)
{
	struct ino d;
	if (ino_get(v, dino, &d) != 0) {
		return 0;
	}
	struct find_ctx f = { name, nlen, 0 };
	if (dir_iter(v, &d, find_fn, &f) != 0) {
		return 0;
	}
	return f.ino;
}

static uint32_t
drive_root(struct drive *d)
{
	if (d->tried) {
		return d->root;
	}
	d->tried = true;
	if (d->vol < 0 || !vol_open(&vols[d->vol])) {
		return 0;
	}
	uint32_t ino = 2;
	if (d->sub[0]) {
		ino = dir_lookup(&vols[d->vol], 2, d->sub, (uint32_t)strlen(d->sub));
		if (!ino) {
			LOG("drive %c: %s has no /%s: the drive starts empty\n", d->letter, vols[d->vol].part, d->sub);
		}
	}
	d->root = ino;
	return ino;
}

/* ======================================================================================== the overlay */

enum { O_NONE, O_FILE, O_DIR, O_WHITE };

struct onode {
	struct onode *next;             /* hash chain */
	struct onode *all;              /* list of every node */
	uint8_t kind;
	bool opaque;                    /* a directory re-created over a deleted one: hides the base below */
	bool seed;                      /* from the staged vendor tree, unchanged: not saved */
	uint8_t *data;
	uint32_t size, cap;
	uint32_t mtime;
	uint16_t klen;
	char key[];                     /* "Z/NVRAM/NVD_DATA/NV01A000" */
};

#define OH 512
static struct onode *oh[OH];
static struct onode *oall;
static uint64_t ovl_bytes;

static uint32_t
khash(const char *k, size_t n)
{
	uint32_t h = 2166136261u;
	for (size_t i = 0; i < n; i++) {
		h = (h ^ (uint8_t)k[i]) * 16777619u;
	}
	return h % OH;
}

static struct onode *
ofind(const char *k, size_t n)
{
	for (struct onode *o = oh[khash(k, n)]; o; o = o->next) {
		if (o->klen == n && memcmp(o->key, k, n) == 0) {
			return o;
		}
	}
	return NULL;
}

static struct onode *
oget(const char *k)
{
	size_t n = strlen(k);
	struct onode *o = ofind(k, n);
	if (o) {
		return o;
	}
	o = fs_alloc(sizeof(*o) + n + 1);
	if (!o) {
		return NULL;
	}
	memcpy(o->key, k, n + 1);
	o->klen = (uint16_t)n;
	uint32_t h = khash(k, n);
	o->next = oh[h];
	oh[h] = o;
	o->all = oall;
	oall = o;
	return o;
}

static bool ovl_dirty;
static uint32_t ovl_changed, ovl_saved;

/* every change: no longer a seed, saved soon */
static void
o_touch(struct onode *o)
{
	o->seed = false;
	o->mtime = now_secs();
	ovl_dirty = true;
	ovl_changed = o->mtime;
}

static void
o_setdata(struct onode *o, uint8_t *data, uint32_t size, uint32_t cap)
{
	if (o->data) {
		fs_free(o->data, o->cap);
		ovl_bytes -= o->cap;
	}
	o->data = data;
	o->size = size;
	o->cap = cap;
	ovl_bytes += cap;
}

static int
o_reserve(struct onode *o, uint32_t need)
{
	if (need <= o->cap) {
		return 0;
	}
	if (need > OVL_FILE_MAX || ovl_bytes + need > OVL_TOTAL_MAX) {
		return ENOSPC;
	}
	uint32_t cap = o->cap ? o->cap : 4096;
	while (cap < need) {
		cap *= 2;
	}
	uint8_t *d = fs_alloc(cap);
	if (!d) {
		return ENOMEM;
	}
	if (o->data) {
		memcpy(d, o->data, o->size);
	}
	o_setdata(o, d, o->size, cap);
	return 0;
}

/* ======================================================================================== paths */

struct obj {
	int kind;                       /* O_NONE, O_FILE, O_DIR */
	struct onode *o;                /* the overlay node (file data / directory), or NULL */
	int vol;                        /* the base below, if any */
	uint32_t ino;
	bool base_dir;                  /* a base directory to merge into listings */
	uint64_t size;
	uint32_t atime, mtime, ctime;
	uint16_t mode;
};

/* MD path (UTF-16LE) -> key "Z/a/b": backslashes to '/', doubled separators collapsed; false when unusable */
static bool
mkkey(const uint8_t *p, uint32_t len, char *key, size_t ksz, struct drive **dp)
{
	char s[KEY_MAX];
	size_t n = 0;
	for (uint32_t i = 0; i + 1 < len && n + 1 < sizeof(s); i += 2) {
		uint16_t c = le16(p + i);
		if (c == 0) {
			break;
		}
		s[n++] = c == '\\' ? '/' : (c >= 0x20 && c < 0x7f) ? (char)c : '?';
	}
	s[n] = 0;
	if (n < 2 || s[1] != ':') {
		return false;
	}
	char letter = s[0] >= 'a' && s[0] <= 'z' ? (char)(s[0] - 32) : s[0];
	*dp = NULL;
	for (size_t i = 0; i < NDRIVE; i++) {
		if (drives[i].letter == letter) {
			*dp = &drives[i];
		}
	}
	size_t k = 0;
	key[k++] = letter;
	for (size_t i = 2; i < n;) {
		while (i < n && s[i] == '/') {
			i++;
		}
		size_t j = i;
		while (j < n && s[j] != '/') {
			j++;
		}
		if (j == i) {
			break;
		}
		if ((j - i == 2 && s[i] == '.' && s[i + 1] == '.') || (j - i == 1 && s[i] == '.')) {
			return false;
		}
		if (k + 1 + (j - i) + 1 > ksz) {
			return false;
		}
		key[k++] = '/';
		memcpy(key + k, s + i, j - i);
		k += j - i;
		i = j;
	}
	key[k] = 0;
	return true;
}

static struct drive *
key_drive(const char *key)
{
	for (size_t i = 0; i < NDRIVE; i++) {
		if (drives[i].letter == key[0]) {
			return &drives[i];
		}
	}
	return NULL;
}

static void
obj_base(struct obj *r, struct vol *v, uint32_t ino)
{
	struct ino in;
	if (ino_get(v, ino, &in) != 0) {
		return;
	}
	r->vol = (int)(v - vols);
	r->ino = ino;
	r->size = in.size;
	r->atime = in.atime;
	r->mtime = in.mtime;
	r->ctime = in.ctime;
	r->mode = in.mode;
}

/* what a key names: overlay first (whiteouts hide, opaque directories cut the base off), then the base */
static void
resolve(const char *key, struct obj *r)
{
	memset(r, 0, sizeof(*r));
	r->vol = -1;
	struct drive *d = key_drive(key);
	if (!d) {
		return;
	}
	struct vol *v = d->vol >= 0 ? &vols[d->vol] : NULL;
	uint32_t ino = drive_root(d);
	bool base = ino != 0;
	struct onode *o = ofind(key, 1);
	if (o && o->kind == O_DIR && o->opaque) {
		base = false;
	}
	size_t n = strlen(key), i = 1;
	bool isdir_base = base;
	while (i < n) {
		size_t j = i + 1;
		while (j < n && key[j] != '/') {
			j++;
		}
		bool last = j >= n;
		o = ofind(key, j);
		if (o && o->kind == O_WHITE) {
			return;
		}
		uint32_t child = 0;
		if (base && isdir_base) {
			child = dir_lookup(v, ino, key + i + 1, (uint32_t)(j - i - 1));
		}
		if (!child) {
			base = false;
		}
		ino = child;
		isdir_base = false;
		if (base) {
			struct ino in;
			if (ino_get(v, ino, &in) != 0) {
				base = false;
			} else {
				isdir_base = (in.mode & S_IFMT_) == S_DIR_;
			}
		}
		if (o && o->kind == O_DIR && o->opaque) {
			base = false;
		}
		if (!last) {
			if (o && o->kind == O_FILE) {
				return;
			}
			if (!(o && o->kind == O_DIR) && !(base && isdir_base)) {
				return;
			}
		}
		i = j;
	}
	/* the full key */
	o = ofind(key, n);
	if (n == 1) {
		r->kind = O_DIR;
		r->o = o;
		if (base) {
			obj_base(r, v, ino);
			r->base_dir = true;
		}
		return;
	}
	if (o && (o->kind == O_FILE || o->kind == O_DIR)) {
		r->kind = o->kind;
		r->o = o;
		r->size = o->kind == O_FILE ? o->size : 0;
		r->atime = r->mtime = r->ctime = o->mtime;
		r->mode = o->kind == O_DIR ? S_DIR_ | 0770 : S_REG_ | 0660;
		if (o->kind == O_DIR && base && isdir_base) {
			r->vol = (int)(v - vols);
			r->ino = ino;
			r->base_dir = true;
		}
		return;
	}
	if (base) {
		obj_base(r, v, ino);
		if ((r->mode & S_IFMT_) == S_DIR_) {
			r->kind = O_DIR;
			r->base_dir = true;
		} else if ((r->mode & S_IFMT_) == S_REG_) {
			r->kind = O_FILE;
		}
	}
}

static uint8_t
obj_attr(const struct obj *r)
{
	uint8_t a = r->kind == O_DIR ? FS_ATTR_DIR : 0;
	if (!r->o && (r->mode & 0222) == 0) {
		a |= FS_ATTR_READ_ONLY;
	}
	return a;
}

/* the parent of a key must be an existing directory */
static bool
parent_ok(const char *key)
{
	char p[KEY_MAX];
	const char *s = strrchr(key, '/');
	if (!s) {
		return false;
	}
	size_t n = (size_t)(s - key);
	memcpy(p, key, n);
	p[n] = 0;
	struct obj r;
	resolve(p, &r);
	return r.kind == O_DIR;
}

/* copy a base file up into the overlay (or create an empty one); the node is returned as a file */
static int
copy_up(const char *key, const struct obj *r, struct onode **op, bool truncate)
{
	struct onode *o = oget(key);
	if (!o) {
		return ENOMEM;
	}
	if (o->kind == O_FILE && o == r->o) {
		if (truncate) {
			o->size = 0;
			o_touch(o);
		}
		*op = o;
		return 0;
	}
	uint32_t size = 0;
	uint8_t *data = NULL;
	uint32_t cap = 0;
	if (!truncate && r->kind == O_FILE && !r->o && r->vol >= 0) {
		if (r->size > OVL_FILE_MAX || ovl_bytes + r->size > OVL_TOTAL_MAX) {
			return ENOSPC;
		}
		cap = r->size ? (uint32_t)r->size : 0;
		if (cap) {
			data = fs_alloc(cap);
			if (!data) {
				return ENOMEM;
			}
			struct ino in;
			int64_t got = -EIO;
			if (ino_get(&vols[r->vol], r->ino, &in) == 0) {
				got = ext_read(&vols[r->vol], &in, 0, data, cap);
			}
			if (got != (int64_t)cap) {
				fs_free(data, cap);
				return EIO;
			}
			size = cap;
		}
	} else if (!truncate && r->kind == O_FILE && r->o && r->o != o && r->o->data) {
		cap = r->o->size;
		data = cap ? fs_alloc(cap) : NULL;
		if (cap && !data) {
			return ENOMEM;
		}
		if (cap) {
			memcpy(data, r->o->data, cap);
		}
		size = cap;
	}
	o_setdata(o, data, size, cap);
	o->kind = O_FILE;
	o->opaque = false;
	o_touch(o);
	*op = o;
	return 0;
}

/* ======================================================================================== handles */

struct handle {
	uint8_t used;                   /* 1 file, 2 directory, 3 find */
	struct onode *o;                /* overlay file, or NULL: base file below */
	int vol;
	struct ino in;
	uint64_t pos;
	bool rdonly;
	char key[KEY_MAX];
	/* find */
	char *names;                    /* NUL-separated, matching the pattern */
	uint32_t names_cap, names_len, next;
	uint8_t attr, mask;
};
static struct handle *ht;               /* [MAX_HANDLE + 1], 1-based */

static int
h_alloc(void)
{
	if (!ht) {
		ht = fs_alloc(sizeof(struct handle) * (MAX_HANDLE + 1));
		if (!ht) {
			return FS_TOO_MANY_FILES;
		}
	}
	for (int i = 1; i <= MAX_HANDLE; i++) {
		if (!ht[i].used) {
			memset(&ht[i], 0, sizeof(ht[i]));
			ht[i].vol = -1;
			return i;
		}
	}
	return FS_TOO_MANY_FILES;
}

static struct handle *
h_get(int32_t h, int kind)
{
	if (!ht || h < 1 || h > MAX_HANDLE || !ht[h].used || (kind && ht[h].used != kind)) {
		return NULL;
	}
	return &ht[h];
}

static void
h_free(struct handle *h)
{
	if (h->names) {
		fs_free(h->names, h->names_cap);
	}
	memset(h, 0, sizeof(*h));
}

static uint64_t
h_size(const struct handle *h)
{
	return h->o ? h->o->size : h->in.size;
}

/* stock FS_CCCI_Open: O_RDONLY for FS_READ_ONLY, O_RDWR otherwise, O_CREAT for FS_CREATE, O_CREAT|O_TRUNC for
 * FS_CREATE_ALWAYS; directories open read only (Z:\NVRAM, mode 0x900) */
static int32_t
fs_open(const char *key, uint32_t mode, int *errp)
{
	struct obj r;
	resolve(key, &r);
	bool ro = (mode & FS_READ_ONLY) && !(mode & (FS_CREATE | FS_CREATE_ALWAYS));
	*errp = 0;
	if (r.kind == O_DIR) {
		if (!ro) {
			return FS_GENERAL_FAILURE;      /* EISDIR */
		}
	} else if (r.kind == O_NONE) {
		if (!(mode & (FS_CREATE | FS_CREATE_ALWAYS))) {
			return FS_FILE_NOT_FOUND;
		}
		if (!parent_ok(key)) {
			return FS_FILE_NOT_FOUND;
		}
	}
	int h = h_alloc();
	if (h < 0) {
		return h;
	}
	struct handle *hp = &ht[h];
	strlcpy(hp->key, key, sizeof(hp->key));
	hp->rdonly = ro;
	if (r.kind == O_DIR) {
		hp->used = 2;
		return h;
	}
	if (r.kind == O_NONE || (mode & FS_CREATE_ALWAYS)) {
		struct onode *o;
		int e = copy_up(key, &r, &o, true);
		if (e) {
			*errp = e;
			return FS_GENERAL_FAILURE;
		}
		hp->o = o;
	} else if (r.o) {
		hp->o = r.o;
	} else {
		hp->vol = r.vol;
		if (ino_get(&vols[r.vol], r.ino, &hp->in) != 0) {
			return FS_GENERAL_FAILURE;
		}
	}
	hp->used = 1;
	return h;
}

static int64_t
h_read(struct handle *h, uint8_t *dst, uint32_t len)
{
	uint64_t size = h_size(h);
	if (h->pos >= size) {
		return 0;
	}
	if (len > size - h->pos) {
		len = (uint32_t)(size - h->pos);
	}
	int64_t got;
	if (h->o) {
		memcpy(dst, h->o->data + h->pos, len);
		got = len;
	} else {
		got = ext_read(&vols[h->vol], &h->in, h->pos, dst, len);
	}
	if (got > 0) {
		h->pos += (uint64_t)got;
	}
	return got;
}

static int
h_make_writable(struct handle *h)
{
	if (h->o) {
		return 0;
	}
	struct obj r;
	resolve(h->key, &r);
	if (r.kind != O_FILE) {
		/* deleted underneath: keep writing to a fresh node */
		memset(&r, 0, sizeof(r));
		r.vol = -1;
	}
	struct onode *o;
	int e = copy_up(h->key, &r, &o, false);
	if (!e) {
		h->o = o;
		h->vol = -1;
	}
	return e;
}

static int64_t
h_write(struct handle *h, const uint8_t *src, uint32_t len)
{
	if (h->used != 1 || h->rdonly) {
		return -EBADF;
	}
	int e = h_make_writable(h);
	if (e) {
		return -e;
	}
	struct onode *o = h->o;
	uint64_t end = h->pos + len;
	if (end > OVL_FILE_MAX) {
		return -ENOSPC;
	}
	if ((e = o_reserve(o, (uint32_t)end)) != 0) {
		return -e;
	}
	if (h->pos > o->size) {
		memset(o->data + o->size, 0, (size_t)(h->pos - o->size));
	}
	memcpy(o->data + h->pos, src, len);
	h->pos = end;
	if (end > o->size) {
		o->size = (uint32_t)end;
	}
	o->kind = O_FILE;
	o_touch(o);
	return len;
}

static int64_t
h_seek(struct handle *h, int64_t off, uint32_t whence)
{
	int64_t base = whence == 0 ? 0 : whence == 1 ? (int64_t)h->pos : whence == 2 ? (int64_t)h_size(h) : -1;
	if (base < 0 || base + off < 0) {
		return -EINVAL;
	}
	h->pos = (uint64_t)(base + off);
	return (int64_t)h->pos;
}

/* ======================================================================================== listings */

struct list_ctx {
	struct handle *h;
	const char *pat;
	const char *dkey;
	bool base;
};

/* stock ccci_fsd's matcher: '?' one character, '*' any run, the rest literal (case-sensitive; "*.*" needs a dot) */
static bool
glob(const char *p, const char *s)
{
	if (*p == '*') {
		return glob(p + 1, s) || (*s && glob(p, s + 1));
	}
	if (*p == 0) {
		return *s == 0;
	}
	if (*s == 0) {
		return false;
	}
	return (*p == '?' || *p == *s) && glob(p + 1, s + 1);
}

static bool
names_has(const struct handle *h, const char *name)
{
	for (uint32_t p = 0; p < h->names_len;) {
		if (strcmp(h->names + p, name) == 0) {
			return true;
		}
		p += (uint32_t)strlen(h->names + p) + 1;
	}
	return false;
}

static void
names_add(struct handle *h, const char *name)
{
	size_t n = strlen(name) + 1;
	if (h->names_len + n > h->names_cap) {
		uint32_t cap = h->names_cap ? h->names_cap * 2 : 4096;
		while (cap < h->names_len + n) {
			cap *= 2;
		}
		char *b = fs_alloc(cap);
		if (!b) {
			return;
		}
		if (h->names) {
			memcpy(b, h->names, h->names_len);
			fs_free(h->names, h->names_cap);
		}
		h->names = b;
		h->names_cap = cap;
	}
	memcpy(h->names + h->names_len, name, n);
	h->names_len += (uint32_t)n;
}

static int
list_fn(void *c, const char *name, uint32_t nlen, __unused uint32_t ino)
{
	struct list_ctx *l = c;
	if ((nlen == 1 && name[0] == '.') || (nlen == 2 && name[0] == '.' && name[1] == '.')) {
		return 0;               /* stock skips them */
	}
	if (l->pat && !glob(l->pat, name)) {
		return 0;
	}
	char k[KEY_MAX];
	if (strlen(l->dkey) + 1 + nlen + 1 > sizeof(k)) {
		return 0;
	}
	snprintf(k, sizeof(k), "%s/%s", l->dkey, name);
	struct onode *o = ofind(k, strlen(k));
	if (o && (o->kind == O_WHITE || o->kind == O_FILE || o->kind == O_DIR)) {
		return 0;               /* hidden, or listed from the overlay */
	}
	if (!names_has(l->h, name)) {
		names_add(l->h, name);
	}
	return 0;
}

/* names in a directory key matching pat (NULL: all), base entries first, then the overlay's own */
static void
list_dir(struct handle *h, const char *dkey, const struct obj *dir, const char *pat)
{
	struct list_ctx l = { h, pat, dkey, true };
	if (dir->base_dir && dir->vol >= 0) {
		struct ino in;
		if (ino_get(&vols[dir->vol], dir->ino, &in) == 0) {
			(void)dir_iter(&vols[dir->vol], &in, list_fn, &l);
		}
	}
	size_t dl = strlen(dkey);
	for (struct onode *o = oall; o; o = o->all) {
		if ((o->kind != O_FILE && o->kind != O_DIR) || o->klen <= dl + 1 || memcmp(o->key, dkey, dl) != 0 ||
		    o->key[dl] != '/' || strchr(o->key + dl + 1, '/')) {
			continue;
		}
		const char *name = o->key + dl + 1;
		if ((!pat || glob(pat, name)) && !names_has(h, name)) {
			names_add(h, name);
		}
	}
}

/* the 52-byte FS_DOSDirEntry stock fills (0x1bae8): attributes +11, times +14/+22 (DOS, stock's day-for-month
 * quirk kept), size +28 */
static uint32_t
dostime(uint32_t t)
{
	uint32_t days = t / 86400, s = t % 86400;
	/* civil from days (UTC) */
	uint32_t z = days + 719468, era = z / 146097, doe = z - era * 146097;
	uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
	uint32_t mday = doy - (153 * mp + 2) / 5 + 1, mon = mp < 10 ? mp + 3 : mp - 9;
	uint32_t year = yoe + era * 400 + (mon <= 2);
	(void)mon;
	uint32_t tm_year = year - 1900;
	uint32_t d = (s % 60 & 31) | ((s / 60 % 60) & 63) << 5 | ((s / 3600 & 31) << 11);
	d = (d | 0x60000000u) + (tm_year << 25);
	d |= (mday & 15) << 21;
	d |= (mday & 31) << 16;
	return d;
}

static void
dos_entry(uint8_t e[52], const struct obj *r, const char *name, uint32_t cap)
{
	memset(e, 0, 52);
	e[11] = obj_attr(r);
	e[12] = strlen(name) < cap ? 1 : 0;
	put32(e + 14, dostime(r->atime));
	put32(e + 22, dostime(r->mtime));
	put32(e + 28, (uint32_t)r->size);
}

/* ======================================================================================== replies */

static uint8_t *rbuf;
static uint32_t rlen_, rnb_;

static void
r_begin(uint32_t op)
{
	put32(rbuf, op | 0xFFFF0000u);
	rlen_ = 8;
	rnb_ = 0;
}

static void
r_blk(const void *d, uint32_t n)
{
	uint32_t pad = (4 - (n & 3)) & 3;
	if (rlen_ + 4 + n + pad > REPLY_MAX + 256) {
		n = 0;
		pad = 0;
	}
	put32(rbuf + rlen_, n);
	if (n) {
		memcpy(rbuf + rlen_ + 4, d, n);
	}
	memset(rbuf + rlen_ + 4 + n, 0, pad);
	rlen_ += 4 + n + pad;
	rnb_++;
}

static void
r_i32(int32_t v)
{
	uint8_t b[4];
	put32(b, (uint32_t)v);
	r_blk(b, 4);
}

/* ======================================================================================== persistence */

/*
 * The overlay is saved to MDFS_OVERLAY (on the iOS root) a few seconds after the MD stops changing it and loaded
 * again at the next MD boot, so its NVRAM writes survive reboots (the partitions themselves stay untouched).
 * Format: "MDFSOVL1", u32 count, records {u8 kind, u8 opaque, u16 klen, u32 mtime, u32 size, key, data, pad to 4},
 * then u32 FNV-1a of everything before it and "END!". Seed nodes (R:/T: from the staged vendor tree) are not saved.
 */
static uint32_t
fnv(uint32_t h, const uint8_t *p, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		h = (h ^ p[i]) * 16777619u;
	}
	return h;
}

static bool persist_on = true, loaded;

static int
ovl_save(void)
{
	if (!loaded) {
		return EAGAIN;          /* never over the saved overlay before it was loaded */
	}
	uint64_t need = 12 + 8;
	uint32_t count = 0;
	for (struct onode *o = oall; o; o = o->all) {
		if (o->seed || o->kind == O_NONE) {
			continue;
		}
		need += 12 + ((o->klen + (o->kind == O_FILE ? o->size : 0) + 3) & ~3u);
		count++;
	}
	if (need > OVL_TOTAL_MAX + (1u << 20)) {
		return EFBIG;
	}
	uint8_t *b = fs_alloc((size_t)need);
	if (!b) {
		return ENOMEM;
	}
	memcpy(b, "MDFSOVL1", 8);
	put32(b + 8, count);
	uint32_t p = 12;
	for (struct onode *o = oall; o; o = o->all) {
		if (o->seed || o->kind == O_NONE) {
			continue;
		}
		uint32_t size = o->kind == O_FILE ? o->size : 0;
		b[p] = o->kind;
		b[p + 1] = o->opaque;
		b[p + 2] = (uint8_t)o->klen;
		b[p + 3] = (uint8_t)(o->klen >> 8);
		put32(b + p + 4, o->mtime);
		put32(b + p + 8, size);
		memcpy(b + p + 12, o->key, o->klen);
		if (size) {
			memcpy(b + p + 12 + o->klen, o->data, size);
		}
		p += 12 + ((o->klen + size + 3) & ~3u);
	}
	put32(b + p, fnv(2166136261u, b, p));
	memcpy(b + p + 4, "END!", 4);
	int e = file_save(MDFS_OVERLAY, b, p + 8);
	fs_free(b, (size_t)need);
	if (!e) {
		ovl_dirty = false;
		ovl_saved = now_secs();
	}
	LOG("overlay saved to " MDFS_OVERLAY ": %u entries, %u bytes -> %d\n", count, p + 8, e);
	return e;
}

static void
ovl_load(void)
{
	uint8_t *b;
	uint32_t len;
	int e = file_load(MDFS_OVERLAY, &b, &len, OVL_TOTAL_MAX + (2u << 20));
	if (e) {
		LOG("no saved overlay (" MDFS_OVERLAY ": %d): the MD starts from the partitions\n", e);
		return;
	}
	if (len < 20 || memcmp(b, "MDFSOVL1", 8) != 0 || memcmp(b + len - 4, "END!", 4) != 0 ||
	    le32(b + len - 8) != fnv(2166136261u, b, len - 8)) {
		LOG("saved overlay damaged (%u bytes): ignored\n", len);
		fs_free(b, len);
		return;
	}
	uint32_t count = le32(b + 8), p = 12, n = 0, bytes = 0;
	for (; n < count && p + 12 <= len - 8; n++) {
		uint8_t kind = b[p], opaque = b[p + 1];
		uint32_t klen = le16(b + p + 2), mtime = le32(b + p + 4), size = le32(b + p + 8);
		if (klen == 0 || klen >= KEY_MAX || (uint64_t)p + 12 + klen + size > len - 8 || kind < O_FILE ||
		    kind > O_WHITE || (kind != O_FILE && size)) {
			break;
		}
		char key[KEY_MAX];
		memcpy(key, b + p + 12, klen);
		key[klen] = 0;
		struct onode *o = oget(key);
		if (!o) {
			break;
		}
		uint8_t *d = NULL;
		if (size && !(d = fs_alloc(size))) {
			break;
		}
		if (size) {
			memcpy(d, b + p + 12 + klen, size);
		}
		o_setdata(o, d, size, size);
		o->kind = kind;
		o->opaque = opaque != 0;
		o->seed = false;
		o->mtime = mtime;
		bytes += size;
		p += 12 + ((klen + size + 3) & ~3u);
	}
	LOG("saved overlay loaded: %u of %u entries, %u KiB of file data\n", n, count, bytes >> 10);
	fs_free(b, len);
	ovl_dirty = false;
}

static int64_t
tar_num(const uint8_t *p, int n)
{
	int64_t v = 0;
	for (int i = 0; i < n && p[i] == ' '; i++) {
	}
	for (int i = 0; i < n; i++) {
		if (p[i] >= '0' && p[i] <= '7') {
			v = v * 8 + (p[i] - '0');
		} else if (p[i] != ' ' && p[i] != 0) {
			return -1;
		}
	}
	return v;
}

/* a seed directory and its parents */
static void
seed_dir(const char *key)
{
	char k[KEY_MAX];
	strlcpy(k, key, sizeof(k));
	for (size_t i = 1; ; i++) {
		if (k[i] == '/' || k[i] == 0) {
			char c = k[i];
			k[i] = 0;
			if (i > 1) {
				struct onode *o = ofind(k, i);
				if (!o) {
					o = oget(k);
					if (o) {
						o->kind = O_DIR;
						o->seed = true;
					}
				}
			}
			k[i] = c;
			if (c == 0) {
				break;
			}
		}
	}
}

/* the staged vendor tree (ustar, members "R/..." for /vendor/etc/md, "T/..." for /vendor/etc/mdota) */
static void
seed_load(void)
{
	uint8_t *b;
	uint32_t len, files = 0, bytes = 0;
	int e = file_load(MDFS_SEED, &b, &len, 32u << 20);
	if (e) {
		LOG("no vendor tree (" MDFS_SEED ": %d): R: and T: start empty\n", e);
		return;
	}
	for (uint32_t p = 0; p + 512 <= len;) {
		const uint8_t *h = b + p;
		if (h[0] == 0) {
			break;
		}
		char name[260];
		size_t n = 0;
		if (memcmp(h + 257, "ustar", 5) == 0 && h[345]) {
			for (int i = 0; i < 155 && h[345 + i] && n + 1 < sizeof(name); i++) {
				name[n++] = (char)h[345 + i];
			}
			name[n++] = '/';
		}
		for (int i = 0; i < 100 && h[i] && n + 1 < sizeof(name); i++) {
			name[n++] = (char)h[i];
		}
		name[n] = 0;
		int64_t size = tar_num(h + 124, 12);
		if (size < 0 || p + 512 + (uint64_t)size > len) {
			break;
		}
		const char *k = name;
		while (k[0] == '.' && k[1] == '/') {
			k += 2;
		}
		size_t kl = strlen(k);
		while (kl > 0 && k[kl - 1] == '/') {
			kl--;
		}
		char key[KEY_MAX];
		if (kl >= 1 && kl < sizeof(key) && (kl == 1 || k[1] == '/') && (k[0] == 'R' || k[0] == 'T')) {
			memcpy(key, k, kl);
			key[kl] = 0;
			if (h[156] == '5') {
				seed_dir(key);
			} else if ((h[156] == '0' || h[156] == 0) && kl > 2) {
				char *sl = strrchr(key, '/');
				*sl = 0;
				seed_dir(key);
				*sl = '/';
				struct onode *o = oget(key);
				uint8_t *d = size ? fs_alloc((size_t)size) : NULL;
				if (o && (!size || d)) {
					if (size) {
						memcpy(d, h + 512, (size_t)size);
					}
					o_setdata(o, d, (uint32_t)size, (uint32_t)size);
					o->kind = O_FILE;
					o->seed = true;
					o->mtime = (uint32_t)tar_num(h + 136, 12);
					files++;
					bytes += (uint32_t)size;
				}
			}
		}
		p += 512 + (uint32_t)((size + 511) & ~511);
	}
	LOG("vendor tree " MDFS_SEED ": %u files, %u KiB in R:/T:\n", files, bytes >> 10);
	fs_free(b, len);
}

/* from the watch loop: save a few seconds after the last change (and not more than every 15 s) */
void
ccci_fs_tick(void)
{
	if (!persist_on || !ovl_dirty) {
		return;
	}
	uint32_t now = now_secs();
	if (now - ovl_changed < 3 || now - ovl_saved < 15) {
		return;
	}
	FS_LOCK();
	(void)ovl_save();
	FS_UNLOCK();
}

/* ======================================================================================== requests */

struct blk {
	const uint8_t *p;
	uint32_t n;
};

static uint32_t
bu32(const struct blk *b)
{
	uint8_t t[4] = { 0 };
	memcpy(t, b->p, MIN(b->n, 4u));
	return le32(t);
}

static const char *
op_name(uint32_t op)
{
	static const char *const names[] = {
		"?", "Open", "Seek", "Read", "Write", "Close", "CloseAll", "CreateDir", "RemoveDir", "GetFileSize",
		"GetFolderSize", "Rename", "Move", "Count", "GetDiskInfo", "Delete", "GetAttributes", "OpenHint",
		"FindFirst", "FindNext", "FindClose", "LockFAT", "UnlockAll", "ShutDown", "XDelete", "ClearDiskFlag",
		"GetDrive", "GetClusterSize", "SetDiskFlag", "OTPWrite", "OTPRead", "OTPQueryLength", "OTPLock",
		"Restore", "CMPT_Read", "Bin_Region_Access", "CMPT_Write", "GetFileDetail",
	};
	return op >= 0x1000 && op - 0x1000 < sizeof(names) / sizeof(names[0]) ? names[op - 0x1000] : "?";
}

static int32_t
errno_fs(int e)
{
	return e == ENOENT ? FS_FILE_NOT_FOUND : e == EACCES ? FS_ACCESS_DENIED : e == EMFILE ? FS_TOO_MANY_FILES :
	       FS_GENERAL_FAILURE;
}

/* FindFirst/FindNext: advance to the next name that passes the attribute test (stock: (a & Attr) == Attr and
 * (a & AttrMask) == 0); reply [i32 handle or status][52 entry][UTF-16 name] */
static int32_t
find_step(struct handle *h, uint32_t cap, uint8_t entry[52], uint8_t *name16, uint32_t *n16)
{
	*n16 = 0;
	while (h->next < h->names_len) {
		const char *name = h->names + h->next;
		h->next += (uint32_t)strlen(name) + 1;
		char k[KEY_MAX];
		snprintf(k, sizeof(k), "%s/%s", h->key, name);
		struct obj r;
		resolve(k, &r);
		if (r.kind == O_NONE) {
			continue;
		}
		uint8_t a = obj_attr(&r);
		if ((a & h->attr) != h->attr || (a & h->mask) != 0) {
			continue;
		}
		dos_entry(entry, &r, name, cap);
		uint32_t c = 0, maxc = cap ? cap - 1 : 0;
		for (; name[c] && c < maxc && c < 255; c++) {
			name16[2 * c] = (uint8_t)name[c];
			name16[2 * c + 1] = 0;
		}
		name16[2 * c] = name16[2 * c + 1] = 0;
		*n16 = 2 * c + 2;
		return 0;
	}
	return FS_NO_MORE_FILES;
}

static void
key_show(const char *key, char *out, size_t n)
{
	/* "Z/NVRAM/X" -> "Z:\NVRAM\X" for the log */
	size_t i = 0;
	if (key[0]) {
		out[i++] = key[0];
		if (i < n - 1) {
			out[i++] = ':';
		}
	}
	for (const char *s = key + 1; *s && i + 1 < n; s++) {
		out[i++] = *s == '/' ? '\\' : *s;
	}
	if (i == 2 && i + 1 < n) {
		out[i++] = '\\';
	}
	out[i] = 0;
}

static int32_t
fs_delete(const char *key, bool dir, bool recursive)
{
	struct obj r;
	resolve(key, &r);
	if (r.kind == O_NONE) {
		return FS_FILE_NOT_FOUND;
	}
	if (!recursive && dir != (r.kind == O_DIR)) {
		return FS_GENERAL_FAILURE;      /* EISDIR / ENOTDIR */
	}
	if (r.kind == O_DIR && !recursive) {
		struct handle tmp;
		memset(&tmp, 0, sizeof(tmp));
		list_dir(&tmp, key, &r, NULL);
		bool empty = tmp.names_len == 0;
		h_free(&tmp);
		if (!empty) {
			return FS_GENERAL_FAILURE;      /* ENOTEMPTY */
		}
	}
	if (strlen(key) == 1) {
		return FS_ACCESS_DENIED;
	}
	struct onode *o = oget(key);
	if (!o) {
		return FS_GENERAL_FAILURE;
	}
	o_setdata(o, NULL, 0, 0);
	o->kind = O_WHITE;
	o->opaque = false;
	o_touch(o);
	if (r.kind == O_DIR) {
		/* the overlay's own entries below go too (base ones are hidden by the whiteout / a later opaque dir) */
		size_t kl = strlen(key);
		for (struct onode *c = oall; c; c = c->all) {
			if (c->klen > kl + 1 && c->key[kl] == '/' && memcmp(c->key, key, kl) == 0 && c->kind != O_WHITE) {
				o_setdata(c, NULL, 0, 0);
				c->kind = O_WHITE;
				c->opaque = false;
				o_touch(c);
			}
		}
	}
	return 0;
}

static int32_t
fs_copy(const char *src, const char *dst, bool kill, bool overwrite)
{
	struct obj s, d;
	resolve(src, &s);
	if (s.kind == O_NONE) {
		return FS_FILE_NOT_FOUND;
	}
	if (s.kind != O_FILE) {
		return FS_GENERAL_FAILURE;      /* directories: not supported (never seen) */
	}
	resolve(dst, &d);
	if (d.kind == O_DIR || (d.kind == O_FILE && !overwrite)) {
		return FS_GENERAL_FAILURE;
	}
	if (d.kind == O_NONE && !parent_ok(dst)) {
		return FS_FILE_NOT_FOUND;
	}
	if (strcmp(src, dst) == 0) {
		return 0;
	}
	struct onode *o = oget(dst);
	if (!o) {
		return FS_GENERAL_FAILURE;
	}
	/* copy_up() of the source's content into the destination node */
	uint32_t cap = (uint32_t)s.size;
	uint8_t *data = NULL;
	if (cap) {
		if (s.size > OVL_FILE_MAX || ovl_bytes + cap > OVL_TOTAL_MAX || !(data = fs_alloc(cap))) {
			return FS_GENERAL_FAILURE;
		}
		if (s.o) {
			memcpy(data, s.o->data, cap);
		} else {
			struct ino in;
			if (ino_get(&vols[s.vol], s.ino, &in) != 0 || ext_read(&vols[s.vol], &in, 0, data, cap) != cap) {
				fs_free(data, cap);
				return FS_GENERAL_FAILURE;
			}
		}
	}
	o_setdata(o, data, cap, cap);
	o->kind = O_FILE;
	o->opaque = false;
	o_touch(o);
	if (kill) {
		(void)fs_delete(src, false, false);
	}
	return 0;
}

static uint64_t
tree_size(const char *key, const struct obj *r, int depth)
{
	if (r->kind == O_FILE) {
		return r->size;
	}
	if (r->kind != O_DIR || depth > 8) {
		return 0;
	}
	struct handle tmp;
	memset(&tmp, 0, sizeof(tmp));
	list_dir(&tmp, key, r, NULL);
	uint64_t sum = 0;
	for (uint32_t p = 0; p < tmp.names_len;) {
		char k[KEY_MAX];
		snprintf(k, sizeof(k), "%s/%s", key, tmp.names + p);
		struct obj c;
		resolve(k, &c);
		sum += tree_size(k, &c, depth + 1);
		p += (uint32_t)strlen(tmp.names + p) + 1;
	}
	h_free(&tmp);
	return sum;
}

static void
handle_one(uint32_t op, const struct blk *b, uint32_t nb)
{
	char key[KEY_MAX], key2[KEY_MAX], shown[KEY_MAX + 4], info[96];
	struct drive *dv = NULL;
	bool kok = nb >= 1 && mkkey(b[0].p, b[0].n, key, sizeof(key), &dv) && dv != NULL;
	int32_t res = FS_PARAM_ERROR;
	bool data_op = false, path_op = true;
	int err = 0;

	info[0] = 0;
	if (kok) {
		key_show(key, shown, sizeof(shown));
	} else {
		strlcpy(shown, nb >= 1 ? "(bad path)" : "", sizeof(shown));
	}
	r_begin(op);
	switch (op) {
	case 0x1001: {                                          /* Open [path][flags] -> [handle] */
		uint32_t mode = nb >= 2 ? bu32(&b[1]) : 0;
		res = kok ? fs_open(key, mode, &err) : FS_PATH_NOT_FOUND;
		r_i32(res);
		snprintf(info, sizeof(info), " mode 0x%x", mode);
		break;
	}
	case 0x1002: {                                          /* Seek [h][off][whence] -> [pos] */
		struct handle *h = h_get((int32_t)bu32(&b[0]), 1);
		int64_t p = h && nb >= 3 ? h_seek(h, (int32_t)bu32(&b[1]), bu32(&b[2])) : -1;
		res = p < 0 ? FS_INVALID_FILE_HANDLE : (int32_t)p;
		r_i32(res);
		data_op = true;
		path_op = false;
		snprintf(info, sizeof(info), "h %d off %d whence %u", (int32_t)bu32(&b[0]), nb >= 2 ? (int32_t)bu32(&b[1]) : 0,
		    nb >= 3 ? bu32(&b[2]) : 0);
		break;
	}
	case 0x1003: {                                          /* Read [h][len] -> [status][n][data] */
		struct handle *h = h_get((int32_t)bu32(&b[0]), 1);
		uint32_t want = nb >= 2 ? bu32(&b[1]) : 0, n = 0;
		uint8_t *tmp = NULL;
		if (!h) {
			res = FS_INVALID_FILE_HANDLE;
		} else {
			want = MIN(want, REPLY_MAX - 64);
			tmp = want ? fs_alloc(want) : NULL;
			int64_t got = want && !tmp ? -ENOMEM : want ? h_read(h, tmp, want) : 0;
			res = got < 0 ? errno_fs((int)-got) : 0;
			n = got > 0 ? (uint32_t)got : 0;
		}
		r_i32(res);
		r_i32((int32_t)n);
		r_blk(tmp, n);
		fs_free(tmp, want);
		data_op = true;
		path_op = false;
		snprintf(info, sizeof(info), "h %d want %u got %u", (int32_t)bu32(&b[0]), nb >= 2 ? bu32(&b[1]) : 0, n);
		break;
	}
	case 0x1004: {                                          /* Write [h][data][len] -> [status][written] */
		struct handle *h = h_get((int32_t)bu32(&b[0]), 1);
		uint32_t len = nb >= 3 ? bu32(&b[2]) : (nb >= 2 ? b[1].n : 0);
		int64_t w = 0;
		if (!h || nb < 2) {
			res = FS_INVALID_FILE_HANDLE;
		} else {
			w = h_write(h, b[1].p, MIN(len, b[1].n));
			res = w < 0 ? (w == -EBADF ? FS_ACCESS_DENIED : errno_fs((int)-w)) : 0;
		}
		r_i32(res);
		r_i32(w > 0 ? (int32_t)w : 0);
		data_op = true;
		path_op = false;
		snprintf(info, sizeof(info), "h %d len %u", (int32_t)bu32(&b[0]), len);
		break;
	}
	case 0x1005: {                                          /* Close [h] -> [status] */
		struct handle *h = h_get((int32_t)bu32(&b[0]), 0);
		res = h && h->used != 3 ? 0 : FS_INVALID_FILE_HANDLE;
		if (res == 0) {
			h_free(h);
		}
		r_i32(res);
		data_op = true;
		path_op = false;
		snprintf(info, sizeof(info), "h %d", (int32_t)bu32(&b[0]));
		break;
	}
	case 0x1006:                                            /* CloseAll -> [0] */
	case 0x1017:                                            /* ShutDown -> (no blocks) */
		for (int i = 1; ht && i <= MAX_HANDLE; i++) {
			if (ht[i].used) {
				h_free(&ht[i]);
			}
		}
		res = 0;
		if (op == 0x1006) {
			r_i32(0);
		} else if (persist_on && ovl_dirty) {
			(void)ovl_save();
		}
		path_op = false;
		break;
	case 0x1007: {                                          /* CreateDir [path] -> [status] */
		struct obj r = { 0 };
		if (!kok) {
			res = FS_PATH_NOT_FOUND;
		} else {
			resolve(key, &r);
			if (r.kind != O_NONE) {
				res = FS_GENERAL_FAILURE;       /* EEXIST: stock answers -18 */
			} else if (!parent_ok(key)) {
				res = FS_FILE_NOT_FOUND;
			} else {
				struct onode *o = oget(key);
				if (!o) {
					res = FS_GENERAL_FAILURE;
				} else {
					o->opaque = o->kind == O_WHITE;
					o->kind = O_DIR;
					o_touch(o);
					res = 0;
				}
			}
		}
		r_i32(res);
		break;
	}
	case 0x1008:                                            /* RemoveDir [path] */
	case 0x100f:                                            /* Delete [path] */
	case 0x1018:                                            /* XDelete [path][flags] (recursive) */
		res = kok ? fs_delete(key, op == 0x1008, op == 0x1018) : FS_PATH_NOT_FOUND;
		r_i32(res);
		break;
	case 0x1009: {                                          /* GetFileSize [h] -> [status][size] */
		struct handle *h = h_get((int32_t)bu32(&b[0]), 1);
		res = h ? 0 : FS_INVALID_FILE_HANDLE;
		r_i32(res);
		r_i32(h ? (int32_t)h_size(h) : 0);
		data_op = true;
		path_op = false;
		snprintf(info, sizeof(info), "h %d size %u", (int32_t)bu32(&b[0]), h ? (uint32_t)h_size(h) : 0);
		break;
	}
	case 0x100a: {                                          /* GetFolderSize [path][flags] -> [size] */
		struct obj r = { 0 };
		if (kok) {
			resolve(key, &r);
		}
		res = !kok ? FS_PATH_NOT_FOUND : r.kind == O_NONE ? FS_FILE_NOT_FOUND :
		    (int32_t)MIN(tree_size(key, &r, 0), (uint64_t)INT32_MAX);
		r_i32(res);
		break;
	}
	case 0x100b:                                            /* Rename [src][dst] */
	case 0x100c: {                                          /* Move [src][dst][flags]: COPY 1, KILL 2, OVERWRITE 0x10000 */
		struct drive *d2;
		uint32_t fl = op == 0x100c && nb >= 3 ? bu32(&b[2]) : 0;
		bool k2 = nb >= 2 && mkkey(b[1].p, b[1].n, key2, sizeof(key2), &d2) && d2;
		if (!kok || !k2) {
			res = FS_PATH_NOT_FOUND;
		} else if (op == 0x100b) {
			res = fs_copy(key, key2, true, true);
		} else {
			res = fs_copy(key, key2, (fl & 2) != 0 || !(fl & 1), (fl & 0x10000) != 0);
		}
		r_i32(res);
		if (k2) {
			char s2[KEY_MAX + 4];
			key_show(key2, s2, sizeof(s2));
			snprintf(info, sizeof(info), " -> %s flags 0x%x", s2, fl);
		}
		break;
	}
	case 0x100d: {                                          /* Count [path][flags] -> [n] */
		struct obj r = { 0 };
		if (kok) {
			resolve(key, &r);
		}
		if (!kok || r.kind == O_NONE) {
			res = kok ? FS_FILE_NOT_FOUND : FS_PATH_NOT_FOUND;
		} else if (r.kind != O_DIR) {
			res = FS_GENERAL_FAILURE;
		} else {
			struct handle tmp;
			memset(&tmp, 0, sizeof(tmp));
			list_dir(&tmp, key, &r, NULL);
			res = 0;
			for (uint32_t p = 0; p < tmp.names_len; p += (uint32_t)strlen(tmp.names + p) + 1) {
				res++;
			}
			h_free(&tmp);
		}
		r_i32(res);
		break;
	}
	case 0x100e: {                                          /* GetDiskInfo [path][flags] -> [status][84] (stock 0x159a0) */
		uint8_t di[84];
		memset(di, 0, sizeof(di));
		struct vol *v = &vols[V_NVDATA];
		bool ok = vol_open(v);
		put32(di + 48, 512);                            /* BytesPerSector */
		put32(di + 52, ok ? v->bs / 512 : 8);           /* SectorsPerCluster */
		put32(di + 56, ok ? (uint32_t)v->blocks : 0x40000);     /* TotalClusters */
		put32(di + 64, 512);                            /* FreeClusters: stock writes 512 */
		res = 0;
		r_i32(0);
		r_blk(di, sizeof(di));
		break;
	}
	case 0x1010: {                                          /* GetAttributes [path] -> [attr] */
		struct obj r = { 0 };
		if (kok) {
			resolve(key, &r);
		}
		res = !kok ? FS_PATH_NOT_FOUND : r.kind == O_NONE ? FS_FILE_NOT_FOUND : obj_attr(&r);
		r_i32(res);
		break;
	}
	case 0x1011: {                                          /* OpenHint [path][flags][hint] -> [status][hint] */
		struct obj r = { 0 };
		if (kok) {
			resolve(key, &r);
		}
		res = !kok ? FS_PATH_NOT_FOUND : r.kind == O_NONE ? FS_FILE_NOT_FOUND : 0;
		r_i32(res);
		r_blk(nb >= 3 ? b[2].p : NULL, nb >= 3 ? b[2].n : 0);
		break;
	}
	case 0x1012: {                                          /* FindFirst [pattern][attr][mask][cap] */
		uint8_t entry[52], name16[2 * 256 + 2];
		uint32_t n16 = 0, cap = nb >= 4 ? bu32(&b[3]) : 0;
		memset(entry, 0, sizeof(entry));
		res = FS_PATH_NOT_FOUND;
		const char *slash = kok ? strrchr(key, '/') : NULL;
		if (slash) {
			char dkey[KEY_MAX];
			size_t dl = (size_t)(slash - key);
			memcpy(dkey, key, dl);
			dkey[dl] = 0;
			struct obj dir;
			resolve(dkey, &dir);
			if (dir.kind != O_DIR) {
				res = FS_PATH_NOT_FOUND;
			} else {
				int h = h_alloc();
				if (h < 0) {
					res = h;
				} else {
					struct handle *hp = &ht[h];
					hp->used = 3;
					strlcpy(hp->key, dkey, sizeof(hp->key));
					hp->attr = nb >= 2 && b[1].n ? b[1].p[0] : 0;
					hp->mask = nb >= 3 && b[2].n ? b[2].p[0] : 0;
					list_dir(hp, dkey, &dir, slash + 1);
					res = find_step(hp, cap, entry, name16, &n16);
					if (res == 0) {
						res = h;
					} else {
						h_free(hp);
					}
				}
			}
		}
		r_i32(res);
		r_blk(entry, sizeof(entry));
		r_blk(name16, n16);
		if (res > 0) {
			snprintf(info, sizeof(info), " -> \"%s\"", ht[res].names);
		}
		break;
	}
	case 0x1013: {                                          /* FindNext [h][cap] */
		uint8_t entry[52], name16[2 * 256 + 2];
		uint32_t n16 = 0;
		memset(entry, 0, sizeof(entry));
		struct handle *h = h_get((int32_t)bu32(&b[0]), 3);
		res = h ? find_step(h, nb >= 2 ? bu32(&b[1]) : 0, entry, name16, &n16) : FS_INVALID_FILE_HANDLE;
		r_i32(res);
		r_blk(entry, sizeof(entry));
		r_blk(name16, n16);
		data_op = true;
		path_op = false;
		snprintf(info, sizeof(info), "h %d", (int32_t)bu32(&b[0]));
		break;
	}
	case 0x1014: {                                          /* FindClose [h] */
		struct handle *h = h_get((int32_t)bu32(&b[0]), 3);
		res = h ? 0 : FS_INVALID_FILE_HANDLE;
		if (h) {
			h_free(h);
		}
		r_i32(res);
		data_op = true;
		path_op = false;
		snprintf(info, sizeof(info), "h %d", (int32_t)bu32(&b[0]));
		break;
	}
	case 0x1015:                                            /* LockFAT, ClearDiskFlag, SetDiskFlag: 0 (stock) */
	case 0x1019:
	case 0x101c:
		res = 0;
		r_i32(0);
		path_op = false;
		break;
	case 0x1016:                                            /* UnlockAll: 1 (stock) */
		res = 1;
		r_i32(1);
		path_op = false;
		break;
	case 0x101a: {                                          /* GetDrive [type][serial][altmask]: 'Z' for type 4 */
		uint32_t t = nb >= 1 ? bu32(&b[0]) : 0;
		res = t == 4 ? 0x5a : FS_PARAM_ERROR;
		r_i32(res);
		path_op = false;
		snprintf(info, sizeof(info), "type %u", t);
		break;
	}
	case 0x101b:                                            /* GetClusterSize */
		res = vol_open(&vols[V_NVDATA]) ? (int32_t)vols[V_NVDATA].bs : 4096;
		r_i32(res);
		path_op = false;
		break;
	case 0x101e:                                            /* OTPRead -> [status][data] */
		res = FS_PARAM_ERROR;
		r_i32(res);
		r_blk(NULL, 0);
		path_op = false;
		break;
	case 0x101f:                                            /* OTPQueryLength -> [status][len] */
		res = FS_PARAM_ERROR;
		r_i32(res);
		r_i32(0);
		path_op = false;
		break;
	case 0x1021:                                            /* Restore (stock: libnvram's bin region): not here */
		res = FS_ACCESS_DENIED;
		r_i32(res);
		break;
	case 0x1022: {                                          /* CMPT_Read [path][desc 40] -> [ops,status][fsize][n][data] */
		uint8_t d[40] = { 0 };
		if (nb >= 2) {
			memcpy(d, b[1].p, MIN(b[1].n, 40u));
		}
		uint32_t steps = le32(d), off = le32(d + 20), whence = le32(d + 24), want = le32(d + 32);
		uint32_t n = 0, fsize = 0;
		uint8_t *tmp = NULL;
		want = MIN(want, REPLY_MAX - 64);
		res = FS_PATH_NOT_FOUND;
		if (kok) {
			int h = fs_open(key, FS_READ_ONLY, &err);
			res = h;
			if (h > 0) {
				struct handle *hp = &ht[h];
				fsize = (uint32_t)h_size(hp);
				res = 0;
				if (hp->used != 1) {
					res = FS_GENERAL_FAILURE;
				} else if ((steps & 0x4) && h_seek(hp, (int32_t)off, whence) < 0) {
					res = FS_GENERAL_FAILURE;
				} else if (want) {
					tmp = fs_alloc(want);
					int64_t got = tmp ? h_read(hp, tmp, want) : -ENOMEM;
					if (got < 0) {
						res = errno_fs((int)-got);
					} else {
						n = (uint32_t)got;
					}
				}
				h_free(hp);
			}
		}
		uint8_t b0[8];
		put32(b0, res == 0 ? steps : 0);
		put32(b0 + 4, (uint32_t)res);
		r_blk(b0, 8);
		r_i32((int32_t)fsize);
		r_i32((int32_t)n);
		r_blk(tmp, n);
		fs_free(tmp, want);
		snprintf(info, sizeof(info), " steps 0x%x off %u len %u got %u size %u", steps, off, le32(d + 32), n, fsize);
		break;
	}
	case 0x1024: {                                          /* CMPT_Write [path][desc][data] -> [ops,status][h][n] */
		uint8_t d[48] = { 0 };
		if (nb >= 2) {
			memcpy(d, b[1].p, MIN(b[1].n, 48u));
		}
		uint32_t flags = le32(d), mode = le32(d + 12), whence = le32(d + 20), len = le32(d + 28);
		int32_t off = (int32_t)le32(d + 16), hnum = (int32_t)le32(d + 32);
		const uint8_t *src = nb >= 3 ? b[2].p : NULL;
		uint32_t have = nb >= 3 ? b[2].n : 0, ops = 0;
		int64_t written = 0;
		if (len == 0 || len > have) {
			len = have;
		}
		res = 0;
		struct handle *h = h_get(hnum, 1);
		if (!h) {
			if (!(flags & 0x1)) {
				res = FS_INVALID_FILE_HANDLE;
			} else if (!kok) {
				res = FS_PATH_NOT_FOUND;
			} else {
				int32_t nh = fs_open(key, (mode & ~FS_READ_ONLY) | FS_CREATE, &err);
				if (nh < 0) {
					res = nh;
				} else {
					hnum = nh;
					h = &ht[nh];
					ops |= 0x1;
				}
			}
		}
		if (res == 0 && (flags & 0x4)) {
			if (h_seek(h, off, whence) < 0) {
				res = FS_GENERAL_FAILURE;
			} else {
				ops |= 0x4;
			}
		}
		if (res == 0 && (flags & 0x20)) {
			written = h_write(h, src, len);
			if (written < 0) {
				res = errno_fs((int)-written);
				written = 0;
			} else {
				ops |= 0x20;
			}
		}
		if (h && (flags & 0x10)) {
			h_free(h);
			ops |= 0x10;
		}
		uint8_t b0[8];
		put32(b0, ops);
		put32(b0 + 4, (uint32_t)res);
		r_blk(b0, 8);
		r_i32(hnum);
		r_i32((int32_t)written);
		snprintf(info, sizeof(info), " flags 0x%x mode 0x%x off %d len %u h %d", flags, mode, off, len, hnum);
		break;
	}
	case 0x1025: {                                          /* GetFileDetail [path] -> [status][mtime, atime, ctime u64] */
		uint8_t det[24];
		memset(det, 0, sizeof(det));
		struct obj r = { 0 };
		if (kok) {
			resolve(key, &r);
		}
		res = !kok ? FS_PATH_NOT_FOUND : r.kind == O_NONE ? FS_FILE_NOT_FOUND : 0;
		if (res == 0) {
			put32(det, r.mtime);
			put32(det + 8, r.atime);
			put32(det + 16, r.ctime);
		}
		r_i32(res);
		r_blk(det, sizeof(det));
		break;
	}
	case 0x1023:                                            /* Bin_Region_Access: stock answers -2 */
	case 0x101d:                                            /* OTPWrite, OTPLock */
	case 0x1020:
	default:
		res = FS_PARAM_ERROR;
		r_i32(res);
		path_op = false;
		break;
	}
	put32(rbuf + 4, rnb_);
	n_req++;
	if (op >= 0x1000 && op < 0x1030) {
		n_ops[op - 0x1000]++;
	}
	bool bad = res < 0 && res != FS_FILE_NOT_FOUND && res != FS_NO_MORE_FILES;
	if (bad) {
		n_err++;
	}
	if (bad || fs_verbose >= 2 || (fs_verbose >= 1 && !data_op)) {
		if (path_op) {
			LOG("#%u %s \"%s\"%s -> %d%s\n", n_req, op_name(op), shown, info, res, err ? " (errno)" : "");
		} else {
			LOG("#%u %s %s -> %d\n", n_req, op_name(op), info, res);
		}
	}
}

int
ccci_fs_request(const uint8_t *req, uint32_t len, uint8_t **reply, uint32_t *rlen)
{
	struct blk b[8];
	uint32_t op, nb, n = 0;

	if (len < 8) {
		return EINVAL;
	}
	op = le32(req);
	nb = le32(req + 4);
	for (uint32_t off = 8; n < nb && n < 8 && off + 4 <= len;) {
		uint32_t l = le32(req + off);
		off += 4;
		if (l > len - off) {
			LOG("request op 0x%x: block %u runs past the end (%u > %u)\n", op, n, l, len - off);
			return EINVAL;
		}
		b[n].p = req + off;
		b[n].n = l;
		n++;
		off += (l + 3) & ~3u;
	}
	for (uint32_t i = n; i < 8; i++) {
		b[i].p = (const uint8_t *)"\0\0\0\0";
		b[i].n = 0;
	}
	FS_LOCK();
	if (!rbuf) {
		rbuf = fs_alloc(REPLY_MAX + 512);
		if (!rbuf) {
			FS_UNLOCK();
			return ENOMEM;
		}
	}
	handle_one(op, b, n);
	*reply = rbuf;
	*rlen = rlen_;
	FS_UNLOCK();
	return 0;
}

void
ccci_fs_reset(void)
{
	FS_LOCK();
	(void)PE_parse_boot_argn("mp_mdfs", &fs_verbose, sizeof(fs_verbose));
	uint32_t p = 1;
	(void)PE_parse_boot_argn("mp_mdfsp", &p, sizeof(p));
	persist_on = p != 0;
	if (!loaded) {
		loaded = true;
		seed_load();
		if (persist_on) {
			ovl_load();
		} else {
			LOG("mp_mdfsp=0: the overlay is neither loaded nor saved\n");
		}
	}
	for (int i = 1; ht && i <= MAX_HANDLE; i++) {
		if (ht[i].used) {
			h_free(&ht[i]);
		}
	}
	FS_UNLOCK();
}

void
ccci_fs_summary(void)
{
	LOG("%u requests, %u errors, overlay %llu KiB; Open %u CMPT_Read %u CMPT_Write %u Read %u Write %u Find %u\n",
	    n_req, n_err, ovl_bytes >> 10, n_ops[1], n_ops[0x22], n_ops[0x24], n_ops[3], n_ops[4], n_ops[0x12] + n_ops[0x13]);
}

/* ======================================================================================== USB link "md fs" */

static char *lo;
static size_t lo_len, lo_pos;
#define LOUT(...) do { if (lo_pos < lo_len) lo_pos += (size_t)snprintf(lo + lo_pos, lo_len - lo_pos, __VA_ARGS__); } while (0)

/* "Z:\NVRAM" (ASCII) -> key */
static bool
ascii_key(const char *s, char *key)
{
	uint8_t u[2 * KEY_MAX];
	size_t n = 0;
	struct drive *d;
	for (; *s && *s != ' ' && n + 2 < sizeof(u); s++) {
		u[n++] = (uint8_t)*s;
		u[n++] = 0;
	}
	u[n++] = 0;
	u[n++] = 0;
	return mkkey(u, (uint32_t)n, key, KEY_MAX, &d) && d;
}

void
ccci_fs_link(const char *args, char *out, size_t outLen)
{
	char key[KEY_MAX];

	lo = out;
	lo_len = outLen;
	lo_pos = 0;
	out[0] = 0;
	while (*args == ' ') {
		args++;
	}
	FS_LOCK();
	if (strncmp(args, "vol", 3) == 0) {
		for (int i = 0; i < NVOL; i++) {
			struct vol *v = &vols[i];
			bool ok = vol_open(v);
			LOUT("%s: %s", v->part, ok ? "ext4" : "unusable");
			if (ok) {
				LOUT(", %u-byte blocks, %llu blocks, %llu free, features 0x%x, %u blocks from the journal", v->bs,
				    v->blocks, v->free_blocks, v->incompat, v->jcount);
			}
			LOUT("\n");
		}
		for (size_t i = 0; i < NDRIVE; i++) {
			struct drive *d = &drives[i];
			uint32_t r = drive_root(d);
			LOUT("%c: %s%s%s root inode %u\n", d->letter, d->vol >= 0 ? vols[d->vol].part : "(none)", d->sub[0] ? "/" : "",
			    d->sub, r);
		}
		LOUT("overlay %llu KiB, %u requests served, %u errors\n", ovl_bytes >> 10, n_req, n_err);
	} else if (strncmp(args, "save", 4) == 0) {
		LOUT("save: %d (%s)\n", ovl_save(), MDFS_OVERLAY);
	} else if (strncmp(args, "ls ", 3) == 0 || strncmp(args, "stat ", 5) == 0 || strncmp(args, "cat ", 4) == 0) {
		const char *p = strchr(args, ' ') + 1;
		struct obj r;
		if (!ascii_key(p, key)) {
			LOUT("bad path\n");
		} else {
			resolve(key, &r);
			if (r.kind == O_NONE) {
				LOUT("%s: not found\n", p);
			} else if (args[0] == 's' || (args[0] == 'l' && r.kind == O_FILE)) {
				LOUT("%s: %s, %llu bytes, mode 0%o, mtime %u, attr 0x%x, %s\n", p, r.kind == O_DIR ? "dir" : "file", r.size,
				    r.mode, r.mtime, obj_attr(&r), r.o ? "overlay" : "base");
			} else if (args[0] == 'l') {
				struct handle tmp;
				memset(&tmp, 0, sizeof(tmp));
				list_dir(&tmp, key, &r, NULL);
				uint32_t count = 0;
				for (uint32_t q = 0; q < tmp.names_len; q += (uint32_t)strlen(tmp.names + q) + 1) {
					char k[KEY_MAX];
					snprintf(k, sizeof(k), "%s/%s", key, tmp.names + q);
					struct obj c;
					resolve(k, &c);
					if (lo_pos + 80 < lo_len) {
						LOUT("%c %8llu %s\n", c.kind == O_DIR ? 'd' : '-', c.size, tmp.names + q);
					}
					count++;
				}
				LOUT("%u entries\n", count);
				h_free(&tmp);
			} else if (r.kind != O_FILE) {
				LOUT("%s: a directory\n", p);
			} else {
				int e;
				int32_t h = fs_open(key, FS_READ_ONLY, &e);
				uint8_t buf[256];
				int64_t got = h > 0 ? h_read(&ht[h], buf, sizeof(buf)) : h;
				if (h > 0) {
					h_free(&ht[h]);
				}
				LOUT("%s: %llu bytes, first %lld:\n", p, r.size, got);
				for (int64_t i = 0; i < got; i++) {
					LOUT("%02x%s", buf[i], (i & 31) == 31 ? "\n" : " ");
				}
				LOUT("\n");
			}
		}
	} else {
		LOUT("md fs vol | ls PATH | stat PATH | cat PATH | save   (PATH like Z:\\NVRAM\\NVD_IMEI)\n");
	}
	FS_UNLOCK();
}
#endif
