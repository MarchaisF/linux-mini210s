// SPDX-License-Identifier: GPL-2.0
/*
 * FriendlyARM Mini210s / Tiny210 1-wire LCD backlight & bezel keys driver
 *
 * Implements the 9600 bps single-wire protocol used by FriendlyARM LCD
 * boards (S700, S70, H43, P43, etc.) over a single GPIO (GPH1_2 on Mini210s):
 *   - REQ_INFO (0x60): LCD panel type & MCU firmware version
 *   - REQ_KEY  (0x30): LCD bezel button(s) (KEY_HOMEPAGE, KEY_MENU, KEY_BACK)
 *   - 0x80 | level   : Backlight brightness (0..127)
 */

#include <linux/backlight.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/workqueue.h>

#define FA_1WIRE_BIT_US		104
#define FA_1WIRE_REQ_KEY	0x30U
#define FA_1WIRE_REQ_TS		0x40U
#define FA_1WIRE_REQ_INFO	0x60U
#define FA_1WIRE_REQ_BL_BASE	0x80U
#define FA_1WIRE_MAX_BRIGHTNESS	127

static const unsigned int fa_1wire_keycodes[] = {
	KEY_HOMEPAGE,
	KEY_MENU,
	KEY_BACK,
};

static const u8 fa_1wire_crc8_tab[256] = {
	0x00, 0x07, 0x0E, 0x09, 0x1C, 0x1B, 0x12, 0x15,
	0x38, 0x3F, 0x36, 0x31, 0x24, 0x23, 0x2A, 0x2D,
	0x70, 0x77, 0x7E, 0x79, 0x6C, 0x6B, 0x62, 0x65,
	0x48, 0x4F, 0x46, 0x41, 0x54, 0x53, 0x5A, 0x5D,
	0xE0, 0xE7, 0xEE, 0xE9, 0xFC, 0xFB, 0xF2, 0xF5,
	0xD8, 0xDF, 0xD6, 0xD1, 0xC4, 0xC3, 0xCA, 0xCD,
	0x90, 0x97, 0x9E, 0x99, 0x8C, 0x8B, 0x82, 0x85,
	0xA8, 0xAF, 0xA6, 0xA1, 0xB4, 0xB3, 0xBA, 0xBD,
	0xC7, 0xC0, 0xC9, 0xCE, 0xDB, 0xDC, 0xD5, 0xD2,
	0xFF, 0xF8, 0xF1, 0xF6, 0xE3, 0xE4, 0xED, 0xEA,
	0xB7, 0xB0, 0xB9, 0xBE, 0xAB, 0xAC, 0xA5, 0xA2,
	0x8F, 0x88, 0x81, 0x86, 0x93, 0x94, 0x9D, 0x9A,
	0x27, 0x20, 0x29, 0x2E, 0x3B, 0x3C, 0x35, 0x32,
	0x1F, 0x18, 0x11, 0x16, 0x03, 0x04, 0x0D, 0x0A,
	0x57, 0x50, 0x59, 0x5E, 0x4B, 0x4C, 0x45, 0x42,
	0x6F, 0x68, 0x61, 0x66, 0x73, 0x74, 0x7D, 0x7A,
	0x89, 0x8E, 0x87, 0x80, 0x95, 0x92, 0x9B, 0x9C,
	0xB1, 0xB6, 0xBF, 0xB8, 0xAD, 0xAA, 0xA3, 0xA4,
	0xF9, 0xFE, 0xF7, 0xF0, 0xE5, 0xE2, 0xEB, 0xEC,
	0xC1, 0xC6, 0xCF, 0xC8, 0xDD, 0xDA, 0xD3, 0xD4,
	0x69, 0x6E, 0x67, 0x60, 0x75, 0x72, 0x7B, 0x7C,
	0x51, 0x56, 0x5F, 0x58, 0x4D, 0x4A, 0x43, 0x44,
	0x19, 0x1E, 0x17, 0x10, 0x05, 0x02, 0x0B, 0x0C,
	0x21, 0x26, 0x2F, 0x28, 0x3D, 0x3A, 0x33, 0x34,
	0x4E, 0x49, 0x40, 0x47, 0x52, 0x55, 0x5C, 0x5B,
	0x76, 0x71, 0x78, 0x7F, 0x6A, 0x6D, 0x64, 0x63,
	0x3E, 0x39, 0x30, 0x37, 0x22, 0x25, 0x2C, 0x2B,
	0x06, 0x01, 0x08, 0x0F, 0x1A, 0x1D, 0x14, 0x13,
	0xAE, 0xA9, 0xA0, 0xA7, 0xB2, 0xB5, 0xBC, 0xBB,
	0x96, 0x91, 0x98, 0x9F, 0x8A, 0x8D, 0x84, 0x83,
	0xDE, 0xD9, 0xD0, 0xD7, 0xC2, 0xC5, 0xCC, 0xCB,
	0xE6, 0xE1, 0xE8, 0xEF, 0xFA, 0xFD, 0xF4, 0xF3,
};

struct fa_1wire_bl {
	struct gpio_desc *gpio;
	struct mutex lock;
	struct delayed_work keepalive_work;
	u8 brightness;
	u8 last_keys;
};

static u8 fa_1wire_crc8(u8 crc, u8 val)
{
	return fa_1wire_crc8_tab[crc ^ val];
}

static int fa_1wire_xfer(struct fa_1wire_bl *bl, u8 req, u32 *resp_out)
{
	u8 crc = fa_1wire_crc8(0xACU, req);
	u16 tx = ((u16)req << 8) | crc;
	u32 rx = 0;
	unsigned long flags;
	int i;

	mutex_lock(&bl->lock);
	local_irq_save(flags);

	gpiod_direction_output(bl->gpio, 1);
	udelay(FA_1WIRE_BIT_US);

	/* Start bit (LOW for 2 bit-times = 208 us, matching FriendlyARM MCU) */
	gpiod_set_value(bl->gpio, 0);
	udelay(2 * FA_1WIRE_BIT_US);

	/* 16-bit request + CRC8, MSB first */
	for (i = 15; i >= 0; i--) {
		gpiod_set_value(bl->gpio, (tx >> i) & 1);
		udelay(FA_1WIRE_BIT_US);
	}

	/* 2-bit turnaround */
	gpiod_set_value(bl->gpio, 1);
	udelay(FA_1WIRE_BIT_US);
	gpiod_direction_input(bl->gpio);
	udelay(FA_1WIRE_BIT_US);

	/* 32-bit response, MSB first */
	for (i = 0; i < 32; i++) {
		rx = (rx << 1) | (gpiod_get_value(bl->gpio) ? 1U : 0U);
		udelay(FA_1WIRE_BIT_US);
	}

	/* Stop bits (HIGH) */
	gpiod_direction_output(bl->gpio, 1);
	udelay(2 * FA_1WIRE_BIT_US);

	local_irq_restore(flags);
	mutex_unlock(&bl->lock);

	if (resp_out)
		*resp_out = rx;

	crc = 0xACU;
	crc = fa_1wire_crc8(crc, (rx >> 24) & 0xff);
	crc = fa_1wire_crc8(crc, (rx >> 16) & 0xff);
	crc = fa_1wire_crc8(crc, (rx >> 8) & 0xff);
	if (crc != (rx & 0xff))
		return -EIO;

	return 0;
}

static void fa_1wire_keepalive_fn(struct work_struct *work)
{
	struct fa_1wire_bl *bl = container_of(work, struct fa_1wire_bl, keepalive_work.work);

	fa_1wire_xfer(bl, FA_1WIRE_REQ_TS, NULL);
	if (bl->brightness < FA_1WIRE_MAX_BRIGHTNESS)
		queue_delayed_work(system_dfl_wq, &bl->keepalive_work, msecs_to_jiffies(50));
}

static int fa_1wire_bl_update_status(struct backlight_device *bd)
{
	struct fa_1wire_bl *bl = bl_get_data(bd);
	int brightness = backlight_get_brightness(bd);

	if (brightness < 0)
		brightness = 0;
	if (brightness > FA_1WIRE_MAX_BRIGHTNESS)
		brightness = FA_1WIRE_MAX_BRIGHTNESS;

	bl->brightness = (u8)brightness;
	fa_1wire_xfer(bl, FA_1WIRE_REQ_BL_BASE | bl->brightness, NULL);
	if (bl->brightness < FA_1WIRE_MAX_BRIGHTNESS)
		mod_delayed_work(system_dfl_wq, &bl->keepalive_work, msecs_to_jiffies(50));
	else
		cancel_delayed_work(&bl->keepalive_work);
	return 0;
}

static const struct backlight_ops fa_1wire_bl_ops = {
	.update_status = fa_1wire_bl_update_status,
};

static void fa_1wire_poll_keys(struct input_dev *input)
{
	struct fa_1wire_bl *bl = input_get_drvdata(input);
	u32 resp = 0;
	u8 keys, changed;
	int i;

	if (fa_1wire_xfer(bl, FA_1WIRE_REQ_KEY, &resp))
		return;

	keys = (resp >> 8) & 0x07;
	changed = keys ^ bl->last_keys;
	if (!changed)
		return;

	bl->last_keys = keys;
	for (i = 0; i < ARRAY_SIZE(fa_1wire_keycodes); i++) {
		if (changed & BIT(i))
			input_report_key(input, fa_1wire_keycodes[i],
					 !!(keys & BIT(i)));
	}
	input_sync(input);
}

static int fa_1wire_bl_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct backlight_properties props = { 0 };
	struct backlight_device *bd;
	struct input_dev *input;
	struct fa_1wire_bl *bl;
	u32 info = 0;
	u32 def_brightness = FA_1WIRE_MAX_BRIGHTNESS;
	int ret, i;

	bl = devm_kzalloc(dev, sizeof(*bl), GFP_KERNEL);
	if (!bl)
		return -ENOMEM;

	mutex_init(&bl->lock);
	INIT_DELAYED_WORK(&bl->keepalive_work, fa_1wire_keepalive_fn);
	bl->brightness = FA_1WIRE_MAX_BRIGHTNESS;
	bl->gpio = devm_gpiod_get(dev, NULL, GPIOD_OUT_HIGH);
	if (IS_ERR(bl->gpio))
		return dev_err_probe(dev, PTR_ERR(bl->gpio), "failed to get 1-wire GPIO\n");

	of_property_read_u32(dev->of_node, "default-brightness-level", &def_brightness);
	if (def_brightness > FA_1WIRE_MAX_BRIGHTNESS)
		def_brightness = FA_1WIRE_MAX_BRIGHTNESS;

	ret = fa_1wire_xfer(bl, FA_1WIRE_REQ_INFO, &info);
	if (ret == 0)
		dev_info(dev, "FriendlyARM 1-wire LCD detected: type=%u fw=%u.%u\n",
			 (info >> 24) & 0xff, (info >> 16) & 0xff, (info >> 8) & 0xff);
	else
		dev_info(dev, "FriendlyARM 1-wire backlight ready (no REQ_INFO reply: 0x%08x)\n",
			 info);

	props.type = BACKLIGHT_RAW;
	props.max_brightness = FA_1WIRE_MAX_BRIGHTNESS;
	props.brightness = def_brightness;

	bd = devm_backlight_device_register(dev, "friendlyarm-1wire", dev, bl,
					    &fa_1wire_bl_ops, &props);
	if (IS_ERR(bd))
		return PTR_ERR(bd);

	platform_set_drvdata(pdev, bl);
	backlight_update_status(bd);

	input = devm_input_allocate_device(dev);
	if (input) {
		input->name = "friendlyarm-1wire-keys";
		input->id.bustype = BUS_HOST;
		input_set_drvdata(input, bl);
		for (i = 0; i < ARRAY_SIZE(fa_1wire_keycodes); i++)
			input_set_capability(input, EV_KEY, fa_1wire_keycodes[i]);
		ret = input_setup_polling(input, fa_1wire_poll_keys);
		if (!ret) {
			input_set_poll_interval(input, 100);
			ret = input_register_device(input);
		}
		if (ret)
			dev_warn(dev, "1-wire keys input registration failed: %d\n", ret);
	}

	return 0;
}

static void fa_1wire_bl_remove(struct platform_device *pdev)
{
	struct fa_1wire_bl *bl = platform_get_drvdata(pdev);

	if (bl)
		cancel_delayed_work_sync(&bl->keepalive_work);
}

static const struct of_device_id fa_1wire_bl_of_match[] = {
	{ .compatible = "friendlyarm,1wire-backlight" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, fa_1wire_bl_of_match);

static struct platform_driver fa_1wire_bl_driver = {
	.driver = {
		.name = "friendlyarm-1wire-bl",
		.of_match_table = fa_1wire_bl_of_match,
	},
	.probe = fa_1wire_bl_probe,
	.remove = fa_1wire_bl_remove,
};
module_platform_driver(fa_1wire_bl_driver);

MODULE_DESCRIPTION("FriendlyARM 1-wire LCD backlight and bezel keys driver");
MODULE_LICENSE("GPL");
