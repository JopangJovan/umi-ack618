#include <linux/init.h>
#include <linux/module.h>
#include <linux/crypto.h>
#include <linux/vmalloc.h>
#include <crypto/internal/scompress.h>

#include "lz4k.h"

static void *lz4k_alloc_ctx(void)
{
	void *ctx = vmalloc(PAGE_SIZE * 2);

	if (!ctx)
		return ERR_PTR(-ENOMEM);
	return ctx;
}

static void lz4k_free_ctx(void *ctx)
{
	vfree(ctx);
}

static int lz4k_scompress(struct crypto_scomp *tfm, const u8 *src,
			  unsigned int slen, u8 *dst, unsigned int *dlen,
			  void *ctx)
{
	int ret = lz4k_compress(ctx, src, dst, slen, *dlen);

	if (ret < 0)
		return -EINVAL;
	if (ret)
		*dlen = ret;
	return 0;
}

static int lz4k_sdecompress(struct crypto_scomp *tfm, const u8 *src,
			    unsigned int slen, u8 *dst, unsigned int *dlen,
			    void *ctx)
{
	int ret = lz4k_decompress(src, dst, slen, *dlen);

	if (ret <= 0)
		return -EINVAL;
	*dlen = ret;
	return 0;
}

static struct scomp_alg scomp_lz4k = {
	.streams = {
		.alloc_ctx = lz4k_alloc_ctx,
		.free_ctx = lz4k_free_ctx,
	},
	.compress = lz4k_scompress,
	.decompress = lz4k_sdecompress,
	.base = {
		.cra_name = "lz4k",
		.cra_driver_name = "lz4k-scomp",
		.cra_module = THIS_MODULE,
	},
};

static int __init lz4k_mod_init(void)
{
	return crypto_register_scomp(&scomp_lz4k);
}

static void __exit lz4k_mod_fini(void)
{
	crypto_unregister_scomp(&scomp_lz4k);
}

module_init(lz4k_mod_init);
module_exit(lz4k_mod_fini);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("lz4k Compression Algorithm");
MODULE_ALIAS_CRYPTO("lz4k");
