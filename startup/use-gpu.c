/* The desktop names the screen (simpledrm) as the drawing device, but only the GPU can draw. Programs that ask libdrm for a device
 * without a render node get the GPU. KWin itself has to see the devices as they are.
 * clang --target=aarch64-linux-gnu -O2 -fPIC -shared -nostdlib -fuse-ld=lld -Wl,-soname,use-gpu.so -o use-gpu.so use-gpu.c */
struct dev { char **nodes; int available; };
extern void *dlopen(const char *, int), *dlsym(void *, const char *);
extern int strncmp(const char *, const char *, unsigned long);
extern char *program_invocation_short_name;
#define RENDER 4 /* 1 << DRM_NODE_RENDER */
int drmGetDeviceFromDevId(unsigned long id, unsigned flags, struct dev **out)
{
	void *h = dlopen("libdrm.so.2", 1);
	int (*real)(unsigned long, unsigned, struct dev **) = h ? dlsym(h, "drmGetDeviceFromDevId") : 0;
	int (*list)(unsigned, struct dev **, int) = h ? dlsym(h, "drmGetDevices2") : 0;
	void (*drop)(struct dev **) = h ? dlsym(h, "drmFreeDevice") : 0;
	struct dev *all[16];
	int r, n, i, gpu = -1;

	if (!real)
		return -38;
	r = real(id, flags, out);
	if (r || !list || !drop || ((*out)->available & RENDER) || !strncmp(program_invocation_short_name, "kwin", 4))
		return r;
	n = list(flags, all, 16);
	for (i = 0; i < n && i < 16; i++) {
		if (gpu < 0 && (all[i]->available & RENDER))
			gpu = i;
		else
			drop(&all[i]);
	}
	if (gpu >= 0) {
		drop(out);
		*out = all[gpu];
	}
	return 0;
}
