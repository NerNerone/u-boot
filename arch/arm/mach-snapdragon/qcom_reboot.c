// SPDX-License-Identifier: GPL-2.0+
/*
 * Reboot targets for Qualcomm SoCs with a PM8916-style PON block:
 * bootloader, recovery, emergency download (EDL) and power off.
 * Register addresses come from the device tree.
 */

#include <command.h>
#include <dm.h>
#include <fastboot.h>
#include <dm/ofnode.h>
#include <asm/io.h>
#include <linux/arm-smccc.h>
#include <linux/delay.h>
#include <power/pmic.h>

#define PON_PS_HOLD_RESET_CTL		0x85a
#define PON_PS_HOLD_RESET_CTL2		0x85b
#define PON_S2_RESET_EN			BIT(7)
#define PON_SOFT_RB_SPARE		0x88f

#define PON_RESET_WARM			0x1
#define PON_RESET_SHUTDOWN		0x4
#define PON_RESET_HARD			0x7

#define PON_REASON_RECOVERY		0x1
#define PON_REASON_BOOTLOADER		0x2

#define SCM_EDLOAD_MODE			0x1

static struct udevice *qcom_pon_pmic(void)
{
	struct udevice *dev;

	u32 usid;

	/* the PON block is on the first PMIC, SPMI slave 0 */
	for (uclass_first_device(UCLASS_PMIC, &dev); dev;
	     uclass_next_device(&dev))
		if (!dev_read_u32_index(dev, "reg", 0, &usid) && !usid)
			return dev;

	return NULL;
}

static int qcom_set_reason(u32 reason)
{
	struct udevice *pmic = qcom_pon_pmic();
	int val;

	if (!pmic)
		return -ENODEV;

	val = pmic_reg_read(pmic, PON_SOFT_RB_SPARE);
	if (val < 0)
		return val;

	return pmic_reg_write(pmic, PON_SOFT_RB_SPARE,
			      (val & 0x3) | (reason << 2));
}

static int qcom_pshold_drop(u32 type)
{
	struct udevice *pmic = qcom_pon_pmic();
	fdt_addr_t pshold;
	ofnode node;
	int ret;

	node = ofnode_by_compatible(ofnode_null(), "qcom,pshold");
	pshold = ofnode_valid(node) ? ofnode_get_addr(node) : FDT_ADDR_T_NONE;
	if (!pmic || pshold == FDT_ADDR_T_NONE)
		return -ENODEV;

	ret = pmic_reg_write(pmic, PON_PS_HOLD_RESET_CTL2, 0);
	if (ret)
		return ret;
	udelay(300);
	ret = pmic_reg_write(pmic, PON_PS_HOLD_RESET_CTL, type);
	if (ret)
		return ret;
	ret = pmic_reg_write(pmic, PON_PS_HOLD_RESET_CTL2, PON_S2_RESET_EN);
	if (ret)
		return ret;

	writel(0, (void *)(uintptr_t)pshold);
	mdelay(5000);

	return -ETIMEDOUT;
}

/* The "boot misc detect" register, as described for the SCM in Linux */
static fdt_addr_t qcom_dload_addr(void)
{
	ofnode node, tcsr;
	fdt_addr_t base;
	u32 phandle, offset;

	node = ofnode_by_compatible(ofnode_null(), "qcom,scm");
	if (!ofnode_valid(node) ||
	    ofnode_read_u32_index(node, "qcom,dload-mode", 0, &phandle) ||
	    ofnode_read_u32_index(node, "qcom,dload-mode", 1, &offset))
		return FDT_ADDR_T_NONE;

	tcsr = ofnode_get_by_phandle(phandle);
	if (!ofnode_valid(tcsr))
		return FDT_ADDR_T_NONE;

	base = ofnode_get_addr(tcsr);

	return base == FDT_ADDR_T_NONE ? base : base + offset;
}

/* Ask the firmware to enter emergency download mode on the next reset */
static int qcom_set_edl(void)
{
	/* BOOT/SET_DLOAD_MODE, then a raw IO write, as SMC64 and SMC32 */
	static const u32 conv[] = { 0xc2000000, 0x82000000 };
	fdt_addr_t dload = qcom_dload_addr();
	struct arm_smccc_res res;
	int i;

	for (i = 0; i < ARRAY_SIZE(conv); i++) {
		arm_smccc_smc(conv[i] | 0x0110, 2, SCM_EDLOAD_MODE, 0,
			      0, 0, 0, 0, &res);
		if (!res.a0)
			return 0;
		if (dload == FDT_ADDR_T_NONE)
			continue;
		arm_smccc_smc(conv[i] | 0x0502, 2, dload,
			      SCM_EDLOAD_MODE, 0, 0, 0, 0, &res);
		if (!res.a0)
			return 0;
	}

	return -EIO;
}

static int do_qcom_reboot(struct cmd_tbl *cmdtp, int flag, int argc,
			  char *const argv[])
{
	u32 type = PON_RESET_HARD;
	int ret = 0;

	if (argc != 2)
		return CMD_RET_USAGE;

	if (!strcmp(argv[1], "bootloader")) {
		ret = qcom_set_reason(PON_REASON_BOOTLOADER);
	} else if (!strcmp(argv[1], "recovery")) {
		ret = qcom_set_reason(PON_REASON_RECOVERY);
	} else if (!strcmp(argv[1], "edl")) {
		ret = qcom_set_edl();
		type = PON_RESET_WARM;
	} else if (!strcmp(argv[1], "poweroff")) {
		type = PON_RESET_SHUTDOWN;
	} else {
		return CMD_RET_USAGE;
	}

	if (!ret)
		ret = qcom_pshold_drop(type);

	printf("qcom_reboot %s failed: %d\n", argv[1], ret);

	return CMD_RET_FAILURE;
}

U_BOOT_CMD(qcom_reboot, 2, 0, do_qcom_reboot,
	   "reboot into a Qualcomm boot mode or power off",
	   "bootloader|recovery|edl|poweroff");

#if CONFIG_IS_ENABLED(FASTBOOT)
/* "fastboot reboot bootloader|recovery": leave the reason for the next boot */
int fastboot_set_reboot_flag(enum fastboot_reboot_reason reason)
{
	switch (reason) {
	case FASTBOOT_REBOOT_REASON_BOOTLOADER:
		return qcom_set_reason(PON_REASON_BOOTLOADER);
	case FASTBOOT_REBOOT_REASON_RECOVERY:
		return qcom_set_reason(PON_REASON_RECOVERY);
	default:
		return -EOPNOTSUPP;
	}
}
#endif
