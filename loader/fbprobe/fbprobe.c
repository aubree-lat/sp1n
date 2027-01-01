#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/dma-buf.h>
#include <linux/scatterlist.h>
#include <linux/dma-mapping.h>

static int fb_fd = 100;
module_param(fb_fd, int, 0);

static int __init fbprobe_init(void)
{
	struct dma_buf *db;
	unsigned long len;
	void *priv;
	struct sg_table *sgt;
	struct scatterlist *sg;

	db = dma_buf_get(fb_fd);
	if (IS_ERR(db)) {
		pr_err("fbprobe: dma_buf_get(%d) failed %ld\n", fb_fd, PTR_ERR(db));
		return PTR_ERR(db);
	}
	priv = db->priv;
	if (!priv) {
		pr_err("fbprobe: no priv\n");
		dma_buf_put(db);
		return -EINVAL;
	}
	len = *(unsigned long *)((char *)priv + 72);
	sgt = (struct sg_table *)((char *)priv + 80);
	sg = sgt->sgl;
	pr_info("fbprobe: fd=%d db=%px size=%zu len=%lu nents=%u orig=%u page_link=%lx off=%u slen=%u phys=%pa\n",
		fb_fd, db, db->size, len, sgt->nents, sgt->orig_nents,
		sg->page_link, sg->offset, sg->length,
		&(phys_addr_t){ page_to_phys(sg_page(sg)) + sg->offset });
	dma_buf_put(db);
	return 0;
}
static void __exit fbprobe_exit(void) {}
module_init(fbprobe_init);
module_exit(fbprobe_exit);
MODULE_LICENSE("GPL");
