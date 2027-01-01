// SPDX-License-Identifier: GPL-2.0-only
/* S Pen of the Galaxy S23 Ultra (Wacom W90xx on I2C). Commands and packets come from Samsung's
 * driver (drivers/input/wacom). The chip runs the firmware it already has; nothing is written to it. */
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/unaligned.h>

#define PACKET 17
#define QUERY_AT 16
#define CMD_STOP 0x30
#define CMD_START 0x31
#define CMD_SURVEY_EXIT 0x2d

static bool debug;
module_param(debug, bool, 0644);

struct qkx_pen {
	struct i2c_client *c;
	struct input_dev *input;
	struct gpio_desc *power, *flash, *slot;
	int max_x, max_y;	/* as the chip counts: x along the long side */
	int errors;
	bool near;
	unsigned int tool;
};

static int send(struct qkx_pen *p, u8 v)
{
	int ret = i2c_master_send(p->c, &v, 1);

	return ret == 1 ? 0 : ret < 0 ? ret : -EIO;
}

static int recv(struct qkx_pen *p, u8 *b, int n)
{
	int ret = i2c_master_recv(p->c, b, n);

	return ret == n ? 0 : ret < 0 ? ret : -EIO;
}

static void away(struct qkx_pen *p)
{
	if (!p->near)
		return;
	input_report_abs(p->input, ABS_PRESSURE, 0);
	input_report_key(p->input, BTN_STYLUS, 0);
	input_report_key(p->input, BTN_TOUCH, 0);
	input_sync(p->input);
	input_report_key(p->input, p->tool, 0);
	input_sync(p->input);
	p->near = false;
}

static void position(struct qkx_pen *p, const u8 *b)
{
	int x = get_unaligned_be16(b + 3), y = p->max_x - get_unaligned_be16(b + 1);
	unsigned int tool = b[0] & 0x40 ? BTN_TOOL_RUBBER : BTN_TOOL_PEN;

	if (!(b[0] & 0x80)) {
		away(p);
		return;
	}
	if (x > p->max_y || y < 0)
		return;
	if (p->near && tool != p->tool)
		away(p);
	p->tool = tool;
	input_report_key(p->input, tool, 1);
	input_report_abs(p->input, ABS_X, x);
	input_report_abs(p->input, ABS_Y, y);
	input_report_abs(p->input, ABS_PRESSURE, get_unaligned_be16(b + 5) & 0xfff);
	input_report_abs(p->input, ABS_DISTANCE, b[7]);
	input_report_abs(p->input, ABS_TILT_X, (s8)b[9]);
	input_report_abs(p->input, ABS_TILT_Y, -(s8)b[8]);
	input_report_key(p->input, BTN_STYLUS, b[0] & 0x20);
	input_report_key(p->input, BTN_TOUCH, p->near && (b[0] & 0x10));	/* first comes near, then touches */
	input_sync(p->input);
	p->near = true;
}

static irqreturn_t pen_irq(int irq, void *data)
{
	struct qkx_pen *p = data;
	u8 b[PACKET];

	if (recv(p, b, sizeof(b))) {
		away(p);
		if (++p->errors < 50) {
			dev_warn_ratelimited(&p->c->dev, "can't read\n");
			msleep(20);
			return IRQ_HANDLED;
		}
		dev_err(&p->c->dev, "50 failed reads in a row, giving up\n");
		disable_irq_nosync(irq);
		return IRQ_HANDLED;
	}
	p->errors = 0;
	if (debug)
		dev_info_ratelimited(&p->c->dev, "packet %*ph\n", 16, b);
	if ((b[0] & 0xf) == 1)
		position(p, b);
	return IRQ_HANDLED;
}

/* Who it is stands behind the place for the position, in every answer while it is stopped. */
static int start(struct qkx_pen *p, u8 *q)
{
	u8 b[32] = { };
	int i, ret = -EIO;

	for (i = 0; i < 3; i++) {
		ret = send(p, CMD_SURVEY_EXIT);
		msleep(50);
		ret = ret ?: send(p, CMD_STOP);
		msleep(50);
		ret = ret ?: recv(p, b, sizeof(b));
		if (!ret && b[QUERY_AT] == 0x0f)
			break;
		dev_info(&p->c->dev, "try %d: %d, %*ph\n", i, ret, 16, b + QUERY_AT);
		ret = ret ?: -ENODEV;
	}
	memcpy(q, b + QUERY_AT, 16);
	return ret;
}

static void quiet(void *data)
{
	struct qkx_pen *p = data;

	send(p, CMD_STOP);	/* the power stays as it was found */
}

static int probe(struct i2c_client *c)
{
	struct device *dev = &c->dev;
	struct qkx_pen *p = devm_kzalloc(dev, sizeof(*p), GFP_KERNEL);
	struct input_dev *in;
	u8 q[16] = { };
	int ret;

	if (!p)
		return -ENOMEM;
	p->c = c;
	p->flash = devm_gpiod_get(dev, "flash", GPIOD_OUT_LOW);	/* high at power-on would start its flash loader */
	if (IS_ERR(p->flash))
		return dev_err_probe(dev, PTR_ERR(p->flash), "flash pin\n");
	p->power = devm_gpiod_get(dev, "power", GPIOD_ASIS);
	if (IS_ERR(p->power))
		return dev_err_probe(dev, PTR_ERR(p->power), "power pin\n");
	p->slot = devm_gpiod_get(dev, "slot", GPIOD_IN);
	if (IS_ERR(p->slot))
		return dev_err_probe(dev, PTR_ERR(p->slot), "slot pin\n");
	ret = gpiod_get_value_cansleep(p->power);
	gpiod_direction_output(p->power, 1);
	if (ret != 1)
		msleep(200);
	dev_info(dev, "power was %s, pen is %s\n", ret == 1 ? "on" : "off", gpiod_get_value_cansleep(p->slot) ? "in its slot" : "out");
	ret = start(p, q);
	if (ret) {
		dev_info(dev, "no good answer, turning it off and on\n");
		gpiod_set_value_cansleep(p->power, 0);
		msleep(100);
		gpiod_set_value_cansleep(p->power, 1);
		msleep(300);
		ret = start(p, q);
	}
	if (ret)
		return dev_err_probe(dev, ret, "the chip does not answer\n");
	p->max_x = get_unaligned_be16(q + 1);
	p->max_y = get_unaligned_be16(q + 3);
	dev_info(dev, "answer %*ph\n", 16, q);
	if (p->max_x < 1000 || p->max_y < 1000)
		return dev_err_probe(dev, -EINVAL, "odd size %d x %d\n", p->max_x, p->max_y);

	in = devm_input_allocate_device(dev);
	if (!in)
		return -ENOMEM;
	p->input = in;
	in->name = "S Pen";
	in->phys = "qkx-pen/input0";
	in->id.bustype = BUS_I2C;
	in->id.vendor = 0x056a;
	__set_bit(INPUT_PROP_DIRECT, in->propbit);
	input_set_abs_params(in, ABS_X, 0, p->max_y, 4, 0);
	input_set_abs_params(in, ABS_Y, 0, p->max_x, 4, 0);
	input_abs_set_res(in, ABS_X, 100);	/* 0.01 mm: 73 x 157 mm */
	input_abs_set_res(in, ABS_Y, 100);
	input_set_abs_params(in, ABS_PRESSURE, 0, get_unaligned_be16(q + 5) ?: 4095, 0, 0);
	input_set_abs_params(in, ABS_DISTANCE, 0, 255, 0, 0);
	input_set_abs_params(in, ABS_TILT_X, -63, 63, 0, 0);
	input_set_abs_params(in, ABS_TILT_Y, -63, 63, 0, 0);
	input_abs_set_res(in, ABS_TILT_X, 57);	/* one step is a degree */
	input_abs_set_res(in, ABS_TILT_Y, 57);
	input_set_capability(in, EV_KEY, BTN_TOOL_PEN);
	input_set_capability(in, EV_KEY, BTN_TOOL_RUBBER);
	input_set_capability(in, EV_KEY, BTN_TOUCH);
	input_set_capability(in, EV_KEY, BTN_STYLUS);
	ret = input_register_device(in);
	if (ret)
		return ret;
	ret = devm_add_action(dev, quiet, p);
	if (ret)
		return ret;
	ret = devm_request_threaded_irq(dev, c->irq, NULL, pen_irq, IRQF_TRIGGER_LOW | IRQF_ONESHOT, "s-pen", p);
	if (ret)
		return dev_err_probe(dev, ret, "interrupt\n");
	return send(p, CMD_START);
}

static const struct of_device_id ids[] = { { .compatible = "qkx,pen" }, { } };
MODULE_DEVICE_TABLE(of, ids);
static struct i2c_driver drv = {
	.probe = probe,
	.driver = { .name = "qkx_pen", .of_match_table = ids },
};
module_i2c_driver(drv);
MODULE_DESCRIPTION("S Pen of the Galaxy S23 Ultra");
MODULE_LICENSE("GPL");
