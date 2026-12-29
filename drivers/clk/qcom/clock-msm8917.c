// SPDX-License-Identifier: BSD-3-Clause
/*
 * Clock and reset driver for the Qualcomm MSM8917 GCC: only what is
 * needed to boot (UART, SDHCI, high speed USB and its PHY, PRNG).
 *
 * Register layout from the Linux gcc-msm8917 driver.
 */

#include <clk-uclass.h>
#include <dm.h>
#include <linux/bitops.h>
#include <dt-bindings/clock/qcom,gcc-msm8917.h>

#include "clock-qcom.h"

#define APCS_GPLL_ENA_VOTE		0x45000
#define APCS_CLOCK_BRANCH_ENA_VOTE	0x45004
#define GPLL0_MODE			0x21000
#define GPLL0_ACTIVE_FLAG		BIT(30)

#define BLSP1_AHB_CBCR			0x1008
#define BLSP1_UART1_APPS_CBCR		0x203c
#define BLSP1_UART1_APPS_CMD_RCGR	0x2044
#define BLSP1_UART2_APPS_CBCR		0x302c
#define BLSP1_UART2_APPS_CMD_RCGR	0x3034

#define SDCC1_APPS_CMD_RCGR		0x42004
#define SDCC2_APPS_CMD_RCGR		0x43004
#define USB_HS_SYSTEM_CMD_RCGR		0x41010

static const struct pll_vote_clk gpll0_vote_clk = {
	.status = GPLL0_MODE,
	.status_bit = GPLL0_ACTIVE_FLAG,
	.ena_vote = APCS_GPLL_ENA_VOTE,
	.vote_bit = BIT(0),
};

static const struct vote_clk gcc_blsp1_ahb_clk = {
	.cbcr_reg = BLSP1_AHB_CBCR,
	.ena_vote = APCS_CLOCK_BRANCH_ENA_VOTE,
	.vote_bit = BIT(10),
};

/* all from GPLL0 (800 MHz); SDHCI divides further for lower rates */
static const struct freq_tbl ftbl_sdcc_apps[] = {
	F(50000000, CFG_CLK_SRC_GPLL0, 16, 0, 0),
	F(100000000, CFG_CLK_SRC_GPLL0, 8, 0, 0),
	F(200000000, CFG_CLK_SRC_GPLL0, 4, 0, 0),
	{ }
};

static const struct freq_tbl ftbl_usb_hs_system[] = {
	F(80000000, CFG_CLK_SRC_GPLL0, 10, 0, 0),
	F(100000000, CFG_CLK_SRC_GPLL0, 8, 0, 0),
	F(133330000, CFG_CLK_SRC_GPLL0, 6, 0, 0),
	{ }
};

static const struct gate_clk msm8917_clks[] = {
	GATE_CLK_POLLED(GCC_PRNG_AHB_CLK, APCS_CLOCK_BRANCH_ENA_VOTE, BIT(8),
			0x13004),
	GATE_CLK_POLLED(GCC_SDCC1_AHB_CLK, 0x4201c, BIT(0), 0x4201c),
	GATE_CLK_POLLED(GCC_SDCC1_APPS_CLK, 0x42018, BIT(0), 0x42018),
	GATE_CLK_POLLED(GCC_SDCC2_AHB_CLK, 0x4301c, BIT(0), 0x4301c),
	GATE_CLK_POLLED(GCC_SDCC2_APPS_CLK, 0x43018, BIT(0), 0x43018),
	GATE_CLK_POLLED(GCC_USB2A_PHY_SLEEP_CLK, 0x4102c, BIT(0), 0x4102c),
	GATE_CLK_POLLED(GCC_USB_HS_AHB_CLK, 0x41008, BIT(0), 0x41008),
	GATE_CLK_POLLED(GCC_USB_HS_PHY_CFG_AHB_CLK, 0x41030, BIT(0), 0x41030),
	GATE_CLK_POLLED(GCC_USB_HS_SYSTEM_CLK, 0x41004, BIT(0), 0x41004),
};

static const struct qcom_reset_map msm8917_resets[] = {
	[GCC_QUSB2_PHY_BCR] = { 0x4103c },
	[GCC_USB_HS_BCR] = { 0x41000 },
	[GCC_USB2_HS_PHY_ONLY_BCR] = { 0x41034 },
};

static ulong msm8917_set_rcg(struct msm_clk_priv *priv, u32 cmd_rcgr,
			     const struct freq_tbl *tbl, ulong rate,
			     u8 mnd_width)
{
	const struct freq_tbl *f = qcom_find_freq(tbl, rate);

	clk_enable_gpll0(priv->base, &gpll0_vote_clk);
	clk_rcg_set_rate_mnd(priv->base, cmd_rcgr, f->pre_div, f->m, f->n,
			     f->src, mnd_width);

	return f->freq;
}

/* 7372800 Hz, the UART block clock for 115200 baud */
static ulong msm8917_set_uart(struct msm_clk_priv *priv, u32 cmd_rcgr,
			      u32 apps_cbcr)
{
	clk_enable_vote_clk(priv->base, &gcc_blsp1_ahb_clk);
	clk_rcg_set_rate_mnd(priv->base, cmd_rcgr, 1, 144, 15625,
			     CFG_CLK_SRC_GPLL0, 16);
	clk_enable_gpll0(priv->base, &gpll0_vote_clk);
	clk_enable_cbc(priv->base + apps_cbcr);

	return 7372800;
}

static ulong msm8917_set_rate(struct clk *clk, ulong rate)
{
	struct msm_clk_priv *priv = dev_get_priv(clk->dev);

	switch (clk->id) {
	case GCC_BLSP1_UART1_APPS_CLK:
		return msm8917_set_uart(priv, BLSP1_UART1_APPS_CMD_RCGR,
					BLSP1_UART1_APPS_CBCR);
	case GCC_BLSP1_UART2_APPS_CLK:
		return msm8917_set_uart(priv, BLSP1_UART2_APPS_CMD_RCGR,
					BLSP1_UART2_APPS_CBCR);
	case GCC_SDCC1_APPS_CLK:
		return msm8917_set_rcg(priv, SDCC1_APPS_CMD_RCGR,
				       ftbl_sdcc_apps, rate, 8);
	case GCC_SDCC2_APPS_CLK:
		return msm8917_set_rcg(priv, SDCC2_APPS_CMD_RCGR,
				       ftbl_sdcc_apps, rate, 8);
	case GCC_USB_HS_SYSTEM_CLK:
		return msm8917_set_rcg(priv, USB_HS_SYSTEM_CMD_RCGR,
				       ftbl_usb_hs_system, rate, 0);
	default:
		return 0;
	}
}

static int msm8917_enable(struct clk *clk)
{
	struct msm_clk_priv *priv = dev_get_priv(clk->dev);

	/* leave the other clocks as the previous bootloader set them */
	if (clk->id >= ARRAY_SIZE(msm8917_clks) || !msm8917_clks[clk->id].reg) {
		debug("%s: unhandled clock %lu\n", __func__, clk->id);
		return 0;
	}

	return qcom_gate_clk_en(priv, clk->id);
}

static struct msm_clk_data msm8917_clk_data = {
	.clks = msm8917_clks,
	.num_clks = ARRAY_SIZE(msm8917_clks),
	.resets = msm8917_resets,
	.num_resets = ARRAY_SIZE(msm8917_resets),
	.enable = msm8917_enable,
	.set_rate = msm8917_set_rate,
};

static const struct udevice_id gcc_msm8917_of_match[] = {
	{
		.compatible = "qcom,gcc-msm8917",
		.data = (ulong)&msm8917_clk_data,
	},
	{ }
};

U_BOOT_DRIVER(gcc_msm8917) = {
	.name		= "gcc_msm8917",
	.id		= UCLASS_NOP,
	.of_match	= gcc_msm8917_of_match,
	.bind		= qcom_cc_bind,
	.flags		= DM_FLAG_PRE_RELOC,
};
