
#include <stdint.h>
#include <stdio.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#define MIN(a,b) ((a)<(b)?(a):(b))
#define SMEM_MD_DRDI 41
static uint8_t dest[65536];
struct smem_rgn { uint64_t ap; uint32_t size; };
static const struct smem_rgn *rgn(int id){static struct smem_rgn d;assert(id==41);d.ap=(uintptr_t)dest;d.size=sizeof dest;return &d;}
static void wr32pa(uint64_t dst,uint32_t n){memcpy((void*)(uintptr_t)dst,&n,4);}
static void ml_phys_write_byte_64(uint64_t dst,uint8_t n){*(uint8_t*)(uintptr_t)dst=n;}
static FILE *img;
static int mtk_ufs_read_part(const char *name,uint64_t off,void *buf,uint32_t len,uint64_t *cap) {
 assert(!strcmp(name,"md1img_b")); if(cap){fseek(img,0,SEEK_END); *cap=ftell(img);} fseek(img,off,SEEK_SET);return len && fread(buf,1,len,img)!=len;
}
#define MD_IMAGE_PART "md1img_b"
static uint64_t drdi_base;
static uint32_t drdi_size, drdi_sets;
static bool drdi_done;

static uint32_t
rpc_word(const uint8_t *p)
{
	uint32_t v;
	memcpy(&v, p, sizeof(v));
	return v;
}

static bool
drdi_locate(void)
{
	uint64_t capacity = 0, off = 0;
	if (mtk_ufs_read_part(MD_IMAGE_PART, 0, NULL, 0, &capacity)) {
		return false;
	}
	for (unsigned i = 0; i < 64 && off <= capacity && capacity - off >= 512; i++) {
		uint8_t hdr[80];
		if (mtk_ufs_read_part(MD_IMAGE_PART, off, hdr, sizeof(hdr), NULL) ||
		    rpc_word(hdr) != 0x58881688 || rpc_word(hdr + 48) != 0x58891689 ||
		    rpc_word(hdr + 52) != 512 || rpc_word(hdr + 72) != 0) {
			return false;
		}
		uint32_t size = rpc_word(hdr + 4), align = rpc_word(hdr + 68);
		off += 512;
		if (size > capacity - off || !align || (align & (align - 1))) {
			return false;
		}
		if (memcmp(hdr + 8, "md1drdi", sizeof("md1drdi")) == 0 && size) {
			drdi_base = off;
			drdi_size = size;
			return true;
		}
		off = (off + size + align - 1) & ~((uint64_t)align - 1);
	}
	return false;
}

static int
drdi_rpc(const uint8_t *p, uint32_t len, uint8_t resp[8])
{
	static uint8_t bounce[4096];
	const struct smem_rgn *r = rgn(SMEM_MD_DRDI);
	resp[0] = 0xff;
	if (len != 188 || !r) {
		return -1;
	}
	resp[1] = p[1];                      /* sequence */
	if (p[0] == 1) {                     /* initialise with up to 15 source ranges */
		drdi_sets = 0;
		resp[4] = 3;                 /* supported wire version */
		resp[6] = 0xff;
		if (p[4] != 3 || !p[5] || p[5] > 15 || (!drdi_size && !drdi_locate())) {
			return -1;
		}
		for (unsigned i = 0; i < p[5]; i++) {
			uint32_t off = rpc_word(p + 8 + 8 * i), size = rpc_word(p + 12 + 8 * i);
			if (off > drdi_size || size > drdi_size - off) {
				return -1;
			}
		}
		drdi_sets = p[5];
		resp[5] = drdi_done ? 0xff : 0;
		resp[6] = 0;
	} else if (p[0] == 2 && drdi_sets) { /* copy chunks into the 64 KiB exchange buffer */
		resp[4] = p[4] == 1 ? 0 : 0xff;
		for (unsigned i = 0; i < drdi_sets && !drdi_done; i++) {
			const uint8_t *entry = p + 8 + i * 12;
			uint32_t src = rpc_word(entry), dst = rpc_word(entry + 4), size = rpc_word(entry + 8);
			if (!size) {
				continue;
			}
			if (src > drdi_size || size > drdi_size - src || dst > r->size || size > r->size - dst) {
				return -1;
			}
			for (uint32_t at = 0; at < size;) {
				uint32_t n = MIN(size - at, (uint32_t)sizeof(bounce));
				if (mtk_ufs_read_part(MD_IMAGE_PART, drdi_base + src + at, bounce, n, NULL)) {
					return -1;
				}
				uint32_t k = 0;
				uint64_t addr = r->ap + dst + at;
				for (; k < n && ((addr + k) & 3); k++) {
					ml_phys_write_byte_64(addr + k, bounce[k]);
				}
				for (; k + 4 <= n; k += 4) {
					wr32pa(addr + k, rpc_word(bounce + k));
				}
				for (; k < n; k++) {
					ml_phys_write_byte_64(addr + k, bounce[k]);
				}
				at += n;
			}
		}
		(void)0;
		if (p[4] == 1) {
			drdi_done = true;
		}
	} else {
		return -1;
	}
	resp[0] = 0;
	return 0;
}


int main(void){
 img=fopen("../../stock/devonn-vendor/md1img.img","rb");assert(img);
 uint8_t req[188]={1,9,0,0,3,1}, resp[8]={0}, expected[4097];
 uint32_t src=0x3cfa0,sz=4097,dst=1;
 memcpy(req+8,&src,4); memcpy(req+12,&sz,4);
 assert(drdi_rpc(req,sizeof req,resp)==0 && resp[1]==9 && resp[4]==3);
 assert(drdi_base==0x20b2320 && drdi_size==0x55f5e0);
 req[0]=2; memcpy(req+12,&dst,4);memcpy(req+16,&sz,4);
 assert(!drdi_rpc(req,sizeof req,resp));fseek(img,0x20b2320+src,SEEK_SET);
 assert(fread(expected,1,sz,img)==sz && !memcmp(dest+1,expected,sz));
 uint32_t bad=65535;memcpy(req+12,&bad,4);assert(drdi_rpc(req,sizeof req,resp)==-1);
 memcpy(req+12,&dst,4);req[4]=1;assert(!drdi_rpc(req,sizeof req,resp) && drdi_done);
 assert(drdi_rpc(req,10,resp)==-1);
 fclose(img);puts("DRDI bounds, chunk copy, final handshake passed");
}
