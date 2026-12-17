/* SPDX-License-Identifier: ISC */
#ifndef _CDP_TXRX_INJECTION_H_
#define _CDP_TXRX_INJECTION_H_

#include <qdf_nbuf.h>

#define CDP_INJECTION_STATUS_SENT_NO_ACK 0x100

struct cdp_tx_injection_info {
	uint32_t chanfreq;
	bool is_data;
	bool no_ack;
};

#ifdef FEATURE_FRAME_INJECTION_SUPPORT
bool wma_injection_get_tx_info(qdf_nbuf_t nbuf,
			       struct cdp_tx_injection_info *info);
void wma_injection_dp_release(qdf_nbuf_t nbuf, uint16_t desc_id);
#endif

#endif /* _CDP_TXRX_INJECTION_H_ */
