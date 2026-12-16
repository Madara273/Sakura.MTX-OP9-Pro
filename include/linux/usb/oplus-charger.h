/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_USB_OPLUS_CHARGER_H
#define _LINUX_USB_OPLUS_CHARGER_H

enum oplus_dwc3_notify_event {
	DWC3_ENUM_DONE,
};

typedef void (*oplus_dwc3_notifier_t)(enum oplus_dwc3_notify_event event);

void oplus_dwc3_set_notifier(oplus_dwc3_notifier_t notify);
int oplus_dwc3_notify_event(enum oplus_dwc3_notify_event event);

#endif
