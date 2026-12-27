// SPDX-License-Identifier: GPL-2.0-only
/*
 * Samsung S5PV210 MLC NAND controller driver with software BCH40/1KiB +
 * BCH16-tags ECC (byte-for-byte compatible with Barebox Mini210s beta).
 */

#include <linux/bch.h>
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/mtd/mtd.h>
#include <linux/mtd/rawnand.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>

#define S5PV210_NFCONF			0x00
#define S5PV210_NFCONT			0x04
#define S5PV210_NFCMMD			0x08
#define S5PV210_NFADDR			0x0c
#define S5PV210_NFDATA			0x10
#define S5PV210_NFSTAT			0x28

#define S5PV210_NFCONF_ADDR_CYCLE	BIT(1)
#define S5PV210_NFCONF_MLC		BIT(3)
#define S5PV210_NFCONT_ENABLE		BIT(0)
#define S5PV210_NFCONT_nFCE0		BIT(1)
#define S5PV210_NFCONT_LOCK		BIT(16)
#define S5PV210_NFSTAT_READY		BIT(0)

#define S5PV210_PAGE_SIZE		8192U
#define S5PV210_OOB_SIZE		640U
#define S5PV210_TAG_OFFSET		4U
#define S5PV210_TAG_SIZE		32U
#define S5PV210_DATA_STEP		1024U
#define S5PV210_DATA_STRENGTH		40U
#define S5PV210_DATA_ECC_OFFSET		36U
#define S5PV210_DATA_ECC_BYTES		70U
#define S5PV210_TAG_STRENGTH		16U
#define S5PV210_TAG_ECC_OFFSET		596U
#define S5PV210_TAG_ECC_BYTES		26U

struct s5pv210_nand_host {
	struct nand_controller controller;
	struct nand_chip chip;
	struct device *dev;
	void __iomem *regs;
	struct clk *clk;
	struct bch_control *bch_data;
	struct bch_control *bch_tags;
	u8 data_mask[S5PV210_DATA_ECC_BYTES];
	u8 tag_mask[S5PV210_TAG_ECC_BYTES];
};

static int s5pv210_ooblayout_ecc(struct mtd_info *mtd, int section,
				 struct mtd_oob_region *oobregion)
{
	if (section == 0) {
		oobregion->offset = S5PV210_DATA_ECC_OFFSET;
		oobregion->length = (S5PV210_PAGE_SIZE / S5PV210_DATA_STEP) *
				    S5PV210_DATA_ECC_BYTES;
		return 0;
	}
	if (section == 1) {
		oobregion->offset = S5PV210_TAG_ECC_OFFSET;
		oobregion->length = S5PV210_TAG_ECC_BYTES;
		return 0;
	}
	return -ERANGE;
}

static int s5pv210_ooblayout_free(struct mtd_info *mtd, int section,
				  struct mtd_oob_region *oobregion)
{
	if (section)
		return -ERANGE;
	oobregion->offset = S5PV210_TAG_OFFSET;
	oobregion->length = S5PV210_TAG_SIZE;
	return 0;
}

static const struct mtd_ooblayout_ops s5pv210_ooblayout_ops = {
	.ecc = s5pv210_ooblayout_ecc,
	.free = s5pv210_ooblayout_free,
};

static void s5pv210_bch_make_mask(struct bch_control *bch, unsigned int len,
				  u8 *scratch, u8 *mask)
{
	unsigned int i;

	memset(scratch, 0xff, len);
	memset(mask, 0, bch->ecc_bytes);
	bch_encode(bch, scratch, len, mask);
	for (i = 0; i < bch->ecc_bytes; i++)
		mask[i] ^= 0xff;
}

static void s5pv210_bch_encode_step(struct bch_control *bch, const u8 *data,
				    unsigned int len, const u8 *mask, u8 *ecc)
{
	unsigned int i;

	memset(ecc, 0, bch->ecc_bytes);
	bch_encode(bch, data, len, ecc);
	for (i = 0; i < bch->ecc_bytes; i++)
		ecc[i] ^= mask[i];
}

static int s5pv210_bch_decode_step(struct bch_control *bch, u8 *data,
				   unsigned int len, const u8 *mask, u8 *ecc)
{
	unsigned int locations[S5PV210_DATA_STRENGTH];
	u8 unmasked[S5PV210_DATA_ECC_BYTES];
	unsigned int i, pos, count;
	int ret;

	for (i = 0; i < bch->ecc_bytes; i++)
		unmasked[i] = ecc[i] ^ mask[i];
	ret = bch_decode(bch, data, len, unmasked, NULL, NULL, locations);
	if (ret < 0)
		return ret;
	count = ret;
	if (count > bch->t)
		return -EBADMSG;
	for (i = 0; i < count; i++)
		if (locations[i] >= (len + bch->ecc_bytes) * 8)
			return -EBADMSG;
	for (i = 0; i < count; i++) {
		pos = locations[i];
		if (pos < len * 8) {
			data[pos / 8] ^= BIT(pos % 8);
		} else {
			pos -= len * 8;
			ecc[pos / 8] ^= BIT(pos % 8);
		}
	}
	return ret;
}

static void s5pv210_read_buf(struct s5pv210_nand_host *host, u8 *buf,
			     unsigned int len)
{
	unsigned int words = len / 4;

	if (words && IS_ALIGNED((uintptr_t)buf, 4)) {
		ioread32_rep(host->regs + S5PV210_NFDATA, buf, words);
		buf += words * 4;
		len -= words * 4;
	}
	if (len)
		ioread8_rep(host->regs + S5PV210_NFDATA, buf, len);
}

static void s5pv210_write_buf(struct s5pv210_nand_host *host, const u8 *buf,
			      unsigned int len)
{
	unsigned int words = len / 4;

	if (words && IS_ALIGNED((uintptr_t)buf, 4)) {
		iowrite32_rep(host->regs + S5PV210_NFDATA, buf, words);
		buf += words * 4;
		len -= words * 4;
	}
	if (len)
		iowrite8_rep(host->regs + S5PV210_NFDATA, buf, len);
}

static int s5pv210_exec_op(struct nand_chip *chip,
			   const struct nand_operation *op, bool check_only)
{
	struct s5pv210_nand_host *host = nand_get_controller_data(chip);
	unsigned int i, j;
	u32 nfcont, nfstat;
	int ret = 0;

	if (check_only)
		return 0;

	nfcont = readl(host->regs + S5PV210_NFCONT);
	writel(nfcont & ~S5PV210_NFCONT_nFCE0, host->regs + S5PV210_NFCONT);

	for (i = 0; i < op->ninstrs; i++) {
		const struct nand_op_instr *instr = &op->instrs[i];

		switch (instr->type) {
		case NAND_OP_CMD_INSTR:
			writeb(instr->ctx.cmd.opcode, host->regs + S5PV210_NFCMMD);
			break;
		case NAND_OP_ADDR_INSTR:
			for (j = 0; j < instr->ctx.addr.naddrs; j++)
				writeb(instr->ctx.addr.addrs[j],
				       host->regs + S5PV210_NFADDR);
			break;
		case NAND_OP_DATA_IN_INSTR:
			s5pv210_read_buf(host, instr->ctx.data.buf.in,
					 instr->ctx.data.len);
			break;
		case NAND_OP_DATA_OUT_INSTR:
			s5pv210_write_buf(host, instr->ctx.data.buf.out,
					  instr->ctx.data.len);
			break;
		case NAND_OP_WAITRDY_INSTR:
			ret = readl_poll_timeout(host->regs + S5PV210_NFSTAT,
						 nfstat,
						 nfstat & S5PV210_NFSTAT_READY,
						 1,
						 instr->ctx.waitrdy.timeout_ms * 1000);
			if (ret)
				goto out;
			break;
		}
		if (instr->delay_ns)
			ndelay(instr->delay_ns);
	}

out:
	nfcont = readl(host->regs + S5PV210_NFCONT);
	writel(nfcont | S5PV210_NFCONT_nFCE0, host->regs + S5PV210_NFCONT);
	return ret;
}

static int s5pv210_read_page_bch40(struct nand_chip *chip, u8 *buf,
				   int oob_required, int page)
{
	struct s5pv210_nand_host *host = nand_get_controller_data(chip);
	struct mtd_info *mtd = nand_to_mtd(chip);
	unsigned int step, max_bf = 0;
	int ret;

	ret = nand_read_page_op(chip, page, 0, buf, mtd->writesize);
	if (ret)
		return ret;
	ret = nand_read_data_op(chip, chip->oob_poi, mtd->oobsize, false, false);
	if (ret)
		return ret;

	for (step = 0; step < S5PV210_PAGE_SIZE / S5PV210_DATA_STEP; step++) {
		ret = s5pv210_bch_decode_step(host->bch_data,
			buf + step * S5PV210_DATA_STEP, S5PV210_DATA_STEP,
			host->data_mask,
			chip->oob_poi + S5PV210_DATA_ECC_OFFSET +
			step * S5PV210_DATA_ECC_BYTES);
		if (ret < 0) {
			mtd->ecc_stats.failed++;
		} else {
			mtd->ecc_stats.corrected += ret;
			if ((unsigned int)ret > max_bf)
				max_bf = ret;
		}
	}

	ret = s5pv210_bch_decode_step(host->bch_tags,
		chip->oob_poi + S5PV210_TAG_OFFSET, S5PV210_TAG_SIZE,
		host->tag_mask, chip->oob_poi + S5PV210_TAG_ECC_OFFSET);
	if (ret < 0) {
		mtd->ecc_stats.failed++;
	} else {
		mtd->ecc_stats.corrected += ret;
		if ((unsigned int)ret > max_bf)
			max_bf = ret;
	}

	return max_bf;
}

static int s5pv210_write_page_bch40(struct nand_chip *chip, const u8 *buf,
				    int oob_required, int page)
{
	struct s5pv210_nand_host *host = nand_get_controller_data(chip);
	struct mtd_info *mtd = nand_to_mtd(chip);
	unsigned int step;
	int ret;

	if (!oob_required)
		memset(chip->oob_poi, 0xff, mtd->oobsize);
	memset(chip->oob_poi, 0xff, S5PV210_TAG_OFFSET);
	memset(chip->oob_poi + S5PV210_TAG_ECC_OFFSET + S5PV210_TAG_ECC_BYTES,
	       0xff, mtd->oobsize - (S5PV210_TAG_ECC_OFFSET + S5PV210_TAG_ECC_BYTES));

	for (step = 0; step < S5PV210_PAGE_SIZE / S5PV210_DATA_STEP; step++)
		s5pv210_bch_encode_step(host->bch_data,
			buf + step * S5PV210_DATA_STEP, S5PV210_DATA_STEP,
			host->data_mask,
			chip->oob_poi + S5PV210_DATA_ECC_OFFSET +
			step * S5PV210_DATA_ECC_BYTES);
	s5pv210_bch_encode_step(host->bch_tags,
		chip->oob_poi + S5PV210_TAG_OFFSET, S5PV210_TAG_SIZE,
		host->tag_mask, chip->oob_poi + S5PV210_TAG_ECC_OFFSET);

	ret = nand_prog_page_begin_op(chip, page, 0, buf, mtd->writesize);
	if (ret)
		return ret;
	ret = nand_write_data_op(chip, chip->oob_poi, mtd->oobsize, false);
	if (ret)
		return ret;
	return nand_prog_page_end_op(chip);
}

static int s5pv210_attach_chip(struct nand_chip *chip)
{
	struct s5pv210_nand_host *host = nand_get_controller_data(chip);
	struct mtd_info *mtd = nand_to_mtd(chip);
	u8 *scratch;

	if (mtd->writesize != S5PV210_PAGE_SIZE ||
	    mtd->oobsize != S5PV210_OOB_SIZE ||
	    mtd->erasesize != SZ_1M) {
		dev_err(host->dev, "unsupported NAND geometry (%u/%u/%u)\n",
			mtd->writesize, mtd->oobsize, mtd->erasesize);
		return -ENODEV;
	}

	host->bch_data = bch_init(14, S5PV210_DATA_STRENGTH, 0, false);
	if (!host->bch_data)
		return -ENOMEM;
	host->bch_tags = bch_init(13, S5PV210_TAG_STRENGTH, 0, false);
	if (!host->bch_tags) {
		bch_free(host->bch_data);
		host->bch_data = NULL;
		return -ENOMEM;
	}
	scratch = kmalloc(S5PV210_DATA_STEP, GFP_KERNEL);
	if (!scratch) {
		bch_free(host->bch_tags);
		bch_free(host->bch_data);
		host->bch_tags = host->bch_data = NULL;
		return -ENOMEM;
	}
	s5pv210_bch_make_mask(host->bch_data, S5PV210_DATA_STEP,
			      scratch, host->data_mask);
	s5pv210_bch_make_mask(host->bch_tags, S5PV210_TAG_SIZE,
			      scratch, host->tag_mask);
	kfree(scratch);

	chip->ecc.engine_type = NAND_ECC_ENGINE_TYPE_ON_HOST;
	chip->ecc.algo = NAND_ECC_ALGO_BCH;
	chip->ecc.size = S5PV210_DATA_STEP;
	chip->ecc.bytes = S5PV210_DATA_ECC_BYTES;
	chip->ecc.strength = S5PV210_DATA_STRENGTH;
	chip->ecc.read_page = s5pv210_read_page_bch40;
	chip->ecc.write_page = s5pv210_write_page_bch40;
	chip->badblockbits = 4;
	chip->options |= NAND_BBM_FIRSTPAGE | NAND_BBM_LASTPAGE;
	mtd->bitflip_threshold = 16;
	mtd_set_ooblayout(mtd, &s5pv210_ooblayout_ops);

	dev_info(host->dev, "S5PV210 MLC NAND BCH40/1KiB + BCH16-tags ready\n");
	return 0;
}

static void s5pv210_detach_chip(struct nand_chip *chip)
{
	struct s5pv210_nand_host *host = nand_get_controller_data(chip);

	bch_free(host->bch_tags);
	bch_free(host->bch_data);
	host->bch_tags = host->bch_data = NULL;
}

static const struct nand_controller_ops s5pv210_nand_ops = {
	.exec_op = s5pv210_exec_op,
	.attach_chip = s5pv210_attach_chip,
	.detach_chip = s5pv210_detach_chip,
};

static int s5pv210_nand_probe(struct platform_device *pdev)
{
	struct s5pv210_nand_host *host;
	struct device_node *np = pdev->dev.of_node, *child;
	struct nand_chip *chip;
	struct mtd_info *mtd;
	u32 nfconf, nfcont;
	int ret;

	host = devm_kzalloc(&pdev->dev, sizeof(*host), GFP_KERNEL);
	if (!host)
		return -ENOMEM;

	host->dev = &pdev->dev;
	host->regs = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(host->regs))
		return PTR_ERR(host->regs);

	host->clk = devm_clk_get_enabled(&pdev->dev, "nand");
	if (IS_ERR(host->clk))
		return PTR_ERR(host->clk);

	nfconf = readl(host->regs + S5PV210_NFCONF);
	nfconf |= S5PV210_NFCONF_ADDR_CYCLE | S5PV210_NFCONF_MLC;
	writel(nfconf, host->regs + S5PV210_NFCONF);

	nfcont = readl(host->regs + S5PV210_NFCONT);
	nfcont |= S5PV210_NFCONT_ENABLE | S5PV210_NFCONT_nFCE0;
	nfcont &= ~S5PV210_NFCONT_LOCK;
	writel(nfcont, host->regs + S5PV210_NFCONT);

	nand_controller_init(&host->controller);
	host->controller.ops = &s5pv210_nand_ops;

	child = of_get_next_available_child(np, NULL);
	if (!child)
		return -ENODEV;

	chip = &host->chip;
	nand_set_controller_data(chip, host);
	nand_set_flash_node(chip, child);
	chip->controller = &host->controller;
	chip->options = NAND_NO_SUBPAGE_WRITE | NAND_SKIP_BBTSCAN;

	mtd = nand_to_mtd(chip);
	mtd->dev.parent = &pdev->dev;
	mtd->name = "s5pv210-nand";

	ret = nand_scan(chip, 1);
	if (ret) {
		of_node_put(child);
		return ret;
	}

	if (of_property_read_bool(pdev->dev.of_node, "samsung,allow-mlc-ubi"))
		mtd->type = MTD_NANDFLASH;

	ret = mtd_device_register(mtd, NULL, 0);
	if (ret) {
		nand_cleanup(chip);
		of_node_put(child);
		return ret;
	}

	platform_set_drvdata(pdev, host);
	of_node_put(child);
	return 0;
}

static void s5pv210_nand_remove(struct platform_device *pdev)
{
	struct s5pv210_nand_host *host = platform_get_drvdata(pdev);

	WARN_ON(mtd_device_unregister(nand_to_mtd(&host->chip)));
	nand_cleanup(&host->chip);
}

static const struct of_device_id s5pv210_nand_of_match[] = {
	{ .compatible = "samsung,s5pv210-nand-bch40" },
	{ }
};
MODULE_DEVICE_TABLE(of, s5pv210_nand_of_match);

static struct platform_driver s5pv210_nand_driver = {
	.probe = s5pv210_nand_probe,
	.remove = s5pv210_nand_remove,
	.driver = {
		.name = "s5pv210-nand-bch40",
		.of_match_table = s5pv210_nand_of_match,
	},
};
module_platform_driver(s5pv210_nand_driver);

MODULE_DESCRIPTION("Samsung S5PV210 MLC NAND BCH40/1KiB driver");
MODULE_LICENSE("GPL");
