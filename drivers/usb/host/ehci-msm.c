// SPDX-License-Identifier: GPL-2.0+
/*
 * Qualcomm EHCI driver
 *
 * (C) Copyright 2015 Mateusz Kulikowski <mateusz.kulikowski@gmail.com>
 *
 * Based on Linux driver
 */

#include <clk.h>
#include <dm.h>
#include <dm/device_compat.h>
#include <dm/lists.h>
#include <errno.h>
#include <usb.h>
#include <usb/ehci-ci.h>
#include <usb/ulpi.h>
#include <wait_bit.h>
#include <asm/gpio.h>
#include <asm/io.h>
#include <linux/compat.h>
#include "ehci.h"

#define MSM_USB_GENCONFIG_2		0xa0
#define GEN2_SESS_VLD_CTRL_EN		BIT(7)
#define USBCMD_SESS_VLD_CTRL		BIT(25)
#define ULPI_RUN			BIT(30)
#define ULPI_WRITE			BIT(29)
#define ULPI_MISC_A_SET			0x97
#define ULPI_MISC_A_VBUSVLDEXT		BIT(0)
#define ULPI_MISC_A_VBUSVLDEXTSEL	BIT(1)

struct msm_ehci_priv {
	struct ehci_ctrl ctrl; /* Needed by EHCI */
	struct usb_ehci *ehci; /* Start of IP core*/
	struct phy phy;
};

struct qcom_ci_hdrc_priv {
	struct clk_bulk clks;
};

static int msm_init_after_reset(struct ehci_ctrl *dev)
{
	struct msm_ehci_priv *p = container_of(dev, struct msm_ehci_priv, ctrl);
	struct usb_ehci *ehci = p->ehci;

	generic_phy_reset(&p->phy);

	/* set mode to host controller */
	writel(CM_HOST, &ehci->usbmode);

	return 0;
}

static const struct ehci_ops msm_ehci_ops = {
	.init_after_reset = msm_init_after_reset
};

static int ehci_usb_probe(struct udevice *dev)
{
	struct msm_ehci_priv *p = dev_get_priv(dev);
	struct usb_ehci *ehci = p->ehci;
	struct usb_plat *plat = dev_get_plat(dev);
	struct ehci_hccr *hccr;
	struct ehci_hcor *hcor;
	int ret;

	hccr = (struct ehci_hccr *)((phys_addr_t)&ehci->caplength);
	hcor = (struct ehci_hcor *)((phys_addr_t)hccr +
			HC_LENGTH(ehci_readl(&(hccr)->cr_capbase)));

	if (generic_phy_get_by_index(dev, 0, &p->phy) == -ENODEV) {
		/* no usable driver: rely on the previous bootloader's setup */
		dev_warn(dev, "no PHY driver, using the PHY as it is\n");
	} else {
		ret = generic_setup_phy(dev, &p->phy, 0, PHY_MODE_USB_HOST, 0);
		if (ret)
			return ret;
	}

	ret = board_usb_init(0, plat->init_type);
	if (ret < 0)
		return ret;

	return ehci_register(dev, hccr, hcor, &msm_ehci_ops, 0,
			     plat->init_type);
}

static int ehci_usb_remove(struct udevice *dev)
{
	struct msm_ehci_priv *p = dev_get_priv(dev);
	int ret;

	ret = ehci_deregister(dev);
	if (ret)
		return ret;

	ret = generic_shutdown_phy(&p->phy);
	if (ret)
		return ret;

	ret = board_usb_init(0, USB_INIT_DEVICE); /* Board specific hook */
	if (ret < 0)
		return ret;

	return 0;
}

static int ehci_usb_of_to_plat(struct udevice *dev)
{
	struct msm_ehci_priv *priv = dev_get_priv(dev);

	priv->ehci = dev_read_addr_ptr(dev);

	if (!priv->ehci)
		return -EINVAL;

	return 0;
}

#if defined(CONFIG_CI_UDC)
/* Little quirk that MSM needs with Chipidea controller
 * Must reinit phy after reset
 */
void ci_init_after_reset(struct ehci_ctrl *ctrl)
{
	struct msm_ehci_priv *p = ctrl->priv;

	generic_phy_reset(&p->phy);

	/*
	 * In device mode VBUS is not wired to the controller: tell the PHY and
	 * the link that the session is valid, or the pull-up never takes effect.
	 * The controller reset has just cleared the USBCMD bit.
	 */
	writel(ULPI_RUN | ULPI_WRITE | ULPI_MISC_A_SET << 16 |
	       ULPI_MISC_A_VBUSVLDEXTSEL | ULPI_MISC_A_VBUSVLDEXT,
	       &p->ehci->ulpi_viewpoint);
	if (wait_for_bit_le32(&p->ehci->ulpi_viewpoint, ULPI_RUN, false,
			      100, false))
		printf("%s: ULPI write timed out\n", __func__);

	setbits_le32((void *)p->ehci + MSM_USB_GENCONFIG_2,
		     GEN2_SESS_VLD_CTRL_EN);
	setbits_le32(&p->ehci->usbcmd, USBCMD_SESS_VLD_CTRL);
}
#endif

U_BOOT_DRIVER(ehci_msm) = {
	.name	= "ehci_msm",
	.id	= UCLASS_USB,
	.of_to_plat = ehci_usb_of_to_plat,
	.probe = ehci_usb_probe,
	.remove = ehci_usb_remove,
	.ops	= &ehci_usb_ops,
	.priv_auto	= sizeof(struct msm_ehci_priv),
	.plat_auto	= sizeof(struct usb_plat),
	.flags	= DM_FLAG_ALLOC_PRIV_DMA,
};

static int qcom_ci_hdrc_probe(struct udevice *dev)
{
	struct qcom_ci_hdrc_priv *p = dev_get_priv(dev);
	int ret;

	ret = clk_get_bulk(dev, &p->clks);
	if (ret && (ret != -ENOSYS && ret != -ENOENT)) {
		dev_err(dev, "Failed to get clocks: %d\n", ret);
		return ret;
	}

	return clk_enable_bulk(&p->clks);
}

static int qcom_ci_hdrc_remove(struct udevice *dev)
{
	struct qcom_ci_hdrc_priv *p = dev_get_priv(dev);

	return clk_release_bulk(&p->clks);
}

static int qcom_ci_hdrc_bind(struct udevice *dev)
{
	ofnode ulpi_node = ofnode_first_subnode(dev_ofnode(dev));
	ofnode phy_node;
	int ret;

	ret = device_bind_driver_to_node(dev, "ehci_msm", "ehci_msm",
					 dev_ofnode(dev), NULL);
	if (ret)
		return ret;

	if (IS_ENABLED(CONFIG_CI_UDC) && CONFIG_IS_ENABLED(DM_USB_GADGET)) {
		ret = device_bind_driver_to_node(dev, "ci_udc", "ci_udc",
						 dev_ofnode(dev), NULL);
		if (ret)
			return ret;
	}

	if (!ofnode_valid(ulpi_node))
		return 0;

	phy_node = ofnode_first_subnode(ulpi_node);
	if (!ofnode_valid(phy_node)) {
		printf("%s: ulpi subnode with no phy\n", __func__);
		return -ENOENT;
	}

	return device_bind_driver_to_node(dev, "msm8916_usbphy", "msm8916_usbphy",
					  phy_node, NULL);
}

static const struct udevice_id qcom_ci_hdrc_ids[] = {
	{ .compatible = "qcom,ci-hdrc", },
	{ }
};

U_BOOT_DRIVER(qcom_ci_hdrc) = {
	.name		= "qcom_ci_hdrc",
	.id		= UCLASS_NOP,
	.of_match	= qcom_ci_hdrc_ids,
	.bind		= qcom_ci_hdrc_bind,
	.probe		= qcom_ci_hdrc_probe,
	.remove		= qcom_ci_hdrc_remove,
	.priv_auto	= sizeof(struct qcom_ci_hdrc_priv),
};
