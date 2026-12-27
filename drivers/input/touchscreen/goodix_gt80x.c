// SPDX-License-Identifier: GPL-2.0
/*
 * Goodix GT80x (GT801) I2C Capacitive Touchscreen Driver for FriendlyARM Mini210s
 */

#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/input/mt.h>
#include <linux/input/touchscreen.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/of.h>

#define GT80X_MAX_FINGERS	5
#define GT80X_REPORT_LEN	34
#define GT80X_REG_REPORT	0x00
#define GT80X_REG_CONFIG	0x30
#define GT80X_REG_VER_CMD	0x69
#define GT80X_REG_VER_DATA	0x6a

struct gt80x_ts {
	struct i2c_client *client;
	struct input_dev *input;
	struct touchscreen_properties prop;
};

static int gt80x_i2c_read(struct i2c_client *client, u8 reg, u8 *buf, int len)
{
	struct i2c_msg msgs[2] = {
		{
			.addr = client->addr,
			.flags = 0,
			.len = 1,
			.buf = &reg,
		},
		{
			.addr = client->addr,
			.flags = I2C_M_RD,
			.len = len,
			.buf = buf,
		},
	};
	int ret = i2c_transfer(client->adapter, msgs, 2);

	return ret == 2 ? 0 : (ret < 0 ? ret : -EIO);
}

static int gt80x_i2c_write(struct i2c_client *client, const u8 *buf, int len)
{
	struct i2c_msg msg = {
		.addr = client->addr,
		.flags = 0,
		.len = len,
		.buf = (u8 *)buf,
	};
	int ret = i2c_transfer(client->adapter, &msg, 1);

	return ret == 1 ? 0 : (ret < 0 ? ret : -EIO);
}

static int gt80x_init_panel(struct gt80x_ts *ts)
{
	u8 cfg[54] = {
		GT80X_REG_CONFIG,
		0x0F, 0x05, 0x06, 0x28, 0x02, 0x14, 0x14, 0x10,
		0x28, 0xB2,
		0x01, 0xE0, /* 480 */
		0x03, 0x20, /* 800 */
		0xED, 0xCB,
		0xA9, 0x87, 0x65, 0x43, 0x21, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x4D, 0xC1, 0x20, 0x01, 0x01, 0x41,
		0x64, 0x3C, 0x1E, 0x28, 0x0E, 0x00, 0x00, 0x00,
		0x00, 0x50, 0x3C, 0x32, 0x71, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x01
	};
	int retry, ret = -EIO;

	for (retry = 0; retry < 15; retry++) {
		u8 ping = 0x00;
		gt80x_i2c_write(ts->client, &ping, 1);
		ret = gt80x_i2c_write(ts->client, cfg, sizeof(cfg));
		if (!ret)
			return 0;
		msleep(30);
	}
	return ret;
}

static void gt80x_read_version(struct gt80x_ts *ts)
{
	u8 cmd[2] = { GT80X_REG_VER_CMD, 0xff };
	u8 ver[41] = { 0 };

	if (gt80x_i2c_write(ts->client, cmd, 2))
		return;
	msleep(50);
	if (!gt80x_i2c_read(ts->client, GT80X_REG_VER_DATA, ver, 40)) {
		ver[40] = '\0';
		dev_info(&ts->client->dev, "Goodix GT80x version: %.40s\n", ver);
	}
	cmd[1] = 0x00;
	gt80x_i2c_write(ts->client, cmd, 2);
}

static irqreturn_t gt80x_irq_handler(int irq, void *dev_id)
{
	struct gt80x_ts *ts = dev_id;
	u8 buf[GT80X_REPORT_LEN];
	u8 mask;
	int i;

	if (gt80x_i2c_read(ts->client, GT80X_REG_REPORT, buf, sizeof(buf)))
		return IRQ_HANDLED;

	mask = buf[0] & 0x1f;
	for (i = 0; i < GT80X_MAX_FINGERS; i++) {
		bool down = (mask & BIT(i)) != 0;

		input_mt_slot(ts->input, i);
		input_mt_report_slot_state(ts->input, MT_TOOL_FINGER, down);
		if (down) {
			unsigned int x, y;

			if (i < 3) {
				int pos = 2 + i * 5;
				x = (buf[pos] << 8) | buf[pos + 1];
				y = (buf[pos + 2] << 8) | buf[pos + 3];
			} else if (i == 3) {
				x = (buf[17] << 8) | buf[24];
				y = (buf[25] << 8) | buf[26];
			} else {
				x = (buf[28] << 8) | buf[29];
				y = (buf[30] << 8) | buf[31];
			}
			touchscreen_report_pos(ts->input, &ts->prop, x, y, true);
		}
	}

	input_mt_sync_frame(ts->input);
	input_sync(ts->input);
	return IRQ_HANDLED;
}

static int gt80x_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct gt80x_ts *ts;
	int ret;

	ts = devm_kzalloc(dev, sizeof(*ts), GFP_KERNEL);
	if (!ts)
		return -ENOMEM;

	ts->client = client;
	ret = gt80x_init_panel(ts);
	if (ret)
		return dev_err_probe(dev, ret, "GT80x panel init failed\n");

	gt80x_read_version(ts);

	ts->input = devm_input_allocate_device(dev);
	if (!ts->input)
		return -ENOMEM;

	ts->input->name = "Goodix GT80x Touchscreen";
	ts->input->id.bustype = BUS_I2C;

	input_set_abs_params(ts->input, ABS_MT_POSITION_X, 0, 799, 0, 0);
	input_set_abs_params(ts->input, ABS_MT_POSITION_Y, 0, 479, 0, 0);
	touchscreen_parse_properties(ts->input, true, &ts->prop);

	ret = input_mt_init_slots(ts->input, GT80X_MAX_FINGERS,
				  INPUT_MT_DIRECT | INPUT_MT_DROP_UNUSED);
	if (ret)
		return ret;

	ret = input_register_device(ts->input);
	if (ret)
		return ret;

	ret = devm_request_threaded_irq(dev, client->irq, NULL, gt80x_irq_handler,
					IRQF_ONESHOT, client->name, ts);
	if (ret)
		return dev_err_probe(dev, ret, "failed to request IRQ %d\n", client->irq);

	dev_info(dev, "Goodix GT80x touchscreen ready (IRQ %d)\n", client->irq);
	return 0;
}

static const struct of_device_id gt80x_of_match[] = {
	{ .compatible = "goodix,gt80x" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, gt80x_of_match);

static const struct i2c_device_id gt80x_id[] = {
	{ "gt80x" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(i2c, gt80x_id);

static struct i2c_driver gt80x_driver = {
	.driver = {
		.name = "goodix-gt80x",
		.of_match_table = gt80x_of_match,
	},
	.probe = gt80x_probe,
	.id_table = gt80x_id,
};
module_i2c_driver(gt80x_driver);

MODULE_DESCRIPTION("Goodix GT80x I2C Touchscreen Driver");
MODULE_LICENSE("GPL");
