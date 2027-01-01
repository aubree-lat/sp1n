/* SPDX-License-Identifier: GPL-2.0 */
#ifndef QKX_CS35L43_H
#define QKX_CS35L43_H
#include <linux/regmap.h>
#define CS35L43_NUM_DEFAULTS 41
struct cs35l43_pll_sysclk_config { int freq; int clk_cfg; };
struct cs35l43_fs_mon_config { int freq; unsigned int fs1; unsigned int fs2; };
extern const struct cs35l43_pll_sysclk_config cs35l43_pll_sysclk[64];
extern const struct cs35l43_fs_mon_config cs35l43_fs_mon[7];
extern const struct reg_default cs35l43_reg[CS35L43_NUM_DEFAULTS];
bool cs35l43_readable_reg(struct device *dev, unsigned int reg);
bool cs35l43_precious_reg(struct device *dev, unsigned int reg);
bool cs35l43_volatile_reg(struct device *dev, unsigned int reg);
#endif
