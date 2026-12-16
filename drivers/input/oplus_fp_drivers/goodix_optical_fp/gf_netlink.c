/************************************************************************************
 ** File: - vendor/fingerprint/goodix/gf_hal/gf_queue.c
 ** OPLUS_FEATURE_FINGERPRINT
 ** Copyright (C), 2008-2018, OPLUS Mobile Comm Corp., Ltd
 **
 ** Description:
 **      Fingerprint SENSORTEST FOR GOODIX (SW23)
 **
 ** Version: 1.0
 ** Date created: 19:23:15,13/03/2018
 ** TAG: BSP.Fingerprint.Basic
 ** --------------------------- Revision History: --------------------------------
 **    <author>      <data>           <desc>
 **    oujinrong     2018/03/13       create the file, add fix for problem for coverity 17731
 **    Ran.Chen    2019/10/23       add for notify_tpinfo_flag
 ************************************************************************************/

#include <linux/init.h>
#include <linux/module.h>
#include <linux/timer.h>
#include <linux/time.h>
#include <linux/types.h>
#include <net/sock.h>
#include <net/netlink.h>
#include "gf_spi.h"

#define MAX_MSGSIZE 32

static u32 portid;
static struct sock *nl_sk;

#ifdef QCOM_PLATFORM
extern struct fp_underscreen_info fp_tpinfo;
extern struct gf_dev gf;
#endif

void sendnlmsg(char *msg)
{
	struct netlink_msg_info info = {};
	u32 destination = READ_ONCE(portid);
	struct nlmsghdr *nlh;
	struct sk_buff *skb;

	if (!msg || !nl_sk || !destination)
		return;

	skb = nlmsg_new(MAX_MSGSIZE, GFP_KERNEL);
	if (!skb)
		return;

	nlh = nlmsg_put(skb, 0, 0, 0, MAX_MSGSIZE, 0);
	if (!nlh) {
		nlmsg_free(skb);
		return;
	}

	BUILD_BUG_ON(sizeof(info) > MAX_MSGSIZE);
	memset(nlmsg_data(nlh), 0, MAX_MSGSIZE);
	info.netlink_cmd = *msg;
#ifdef QCOM_PLATFORM
	if (gf.notify_tpinfo_flag &&
	    (info.netlink_cmd == GF_NET_EVENT_TP_TOUCHDOWN ||
	     info.netlink_cmd == GF_NET_EVENT_TP_TOUCHUP))
		info.tp_info = fp_tpinfo;
#endif
	memcpy(nlmsg_data(nlh), &info, sizeof(info));

	if (netlink_unicast(nl_sk, skb, destination, MSG_DONTWAIT) < 0)
		pr_debug("goodix_fp: netlink delivery failed\n");
}

static void nl_data_ready(struct sk_buff *skb)
{
	if (skb->len < NLMSG_HDRLEN || !nlmsg_ok(nlmsg_hdr(skb), skb->len))
		return;

	WRITE_ONCE(portid, NETLINK_CB(skb).portid);
}

int netlink_init(void)
{
	struct netlink_kernel_cfg cfg = {
		.input = nl_data_ready,
	};

	nl_sk = netlink_kernel_create(&init_net, NETLINK_TEST, &cfg);
	return nl_sk ? 0 : -ENOMEM;
}

void netlink_exit(void)
{
	if(nl_sk != NULL){
		netlink_kernel_release(nl_sk);
		nl_sk = NULL;
	}

	pr_info("self module exited\n");
}

