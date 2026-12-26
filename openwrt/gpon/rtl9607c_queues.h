/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_QUEUES_H
#define UF_RTL9607C_QUEUES_H

/* Known values of the RTL9607C rev. A in the UF-WIFI, for receive ring 2,
 * its interrupt and steering, OMCI frames and the PON transmit scheduler.
 * The driver and the virtual device both use this file.
 *
 *   STOCK  read in the kernel or OMCI program of the stock firmware v4.0.4
 *   SDK    only in the public Realtek code for a sister board
 *   GUESS  a deduction that no source states
 *
 * No value was measured on a board. A value here does not enable anything:
 * a complete board profile must still ask for each part. */

/* GMAC words shared with the LAN, relative to the GMAC block. */
#define UF_GMAC_CONFIG        0x4cU		/* STOCK */
#define UF_GMAC_CONFIG_SPLIT  (1U << 24)	/* STOCK: one interrupt bit per ring */
#define UF_GMAC_CONFIG_REASON (3U << 22)	/* STOCK: sideband tag. See README, open question */
#define UF_GMAC_IO_CMD        0x1434U		/* STOCK */
#define UF_GATE_IO1           0x1438U		/* STOCK: IO_CMD1 */
#define UF_GATE_MULTI         (1U << 25)	/* STOCK: use more than one receive ring */
#define UF_GATE_RX2           (1U << 17)	/* STOCK: enable ring 2 */

/* Receive ring 2. Four words, 16 bytes per ring from ring 2 to ring 6. */
#define UF_RING2_BASE           0x1390U		/* STOCK */
#define UF_RING2_SIZE           0x1394U		/* STOCK: low half size-1, high half current descriptor */
#define UF_RING2_CPU            0x1398U		/* STOCK: CPU descriptor number, also count-1 */
#define UF_RING2_THRESHOLD      0x139cU		/* STOCK */
#define UF_RING2_SIZE_MASK      0x00000fffU	/* STOCK */
#define UF_RING2_OFFSET_MASK    0xffff0000U	/* STOCK. Only 12 of these bits can matter: GUESS */
#define UF_RING2_CPU_MASK       0x00000fffU	/* STOCK */
#define UF_RING2_THRESHOLD_MASK 0x0fff0fffU	/* SDK, field widths GUESS */
#define UF_RING2_THRESHOLDS     0x00100030U	/* STOCK: assert at 16, release at 48 */

/* No register reports the buffer stride, the shift or whether the ring is
 * idle. The length is in each descriptor and the shift is fixed. */
#define UF_RING2_COUNT  256U			/* STOCK */
#define UF_RING2_STRIDE 1600U			/* STOCK */
#define UF_RING2_SHIFT  2U			/* STOCK */

/* Interrupts. Ring n uses bit n-1 in IMR0 and ISR1 after the split. */
#define UF_RX_IMR0        0xd0U			/* STOCK */
#define UF_RX_ISR1        0xd8U			/* STOCK: write one to clear */
#define UF_RING2_ENABLE   (1U << 1)		/* STOCK */
#define UF_RING2_PENDING  (1U << 1)		/* STOCK */
#define UF_RING1_EVENT    (1U << 0)		/* STOCK bit. LAN events move here: GUESS */
#define UF_RX_ISR1_OTHERS 0x1f1f003dU		/* STOCK for 0x3d, SDK for the transmit part */

/* Steering. Each nibble maps one frame priority to a ring number. OMCI has
 * priority 7. The stock map 0x65432111 sends it to ring 6. Any frame with
 * priority 7 lands in ring 2, so the reason check must stay. */
#define UF_GATE_ROUTE         0x1370U		/* STOCK */
#define UF_GATE_ROUTES        7U		/* STOCK: seven words, same value. Their roles are unknown */
#define UF_OMCI_PRIORITIES    0x80U		/* STOCK */
#define UF_OMCI_RING          2U		/* GUESS: one nibble per priority, rings from 1 */
#define UF_OMCI_ROUTE         0x21111111U	/* GUESS */

/* The management channel. */
#define UF_OMCC_SID        127U			/* STOCK */
#define UF_OMCC_TCONT      31U			/* STOCK */
#define UF_OMCC_LOCAL      24U			/* STOCK. Physical queue 32*(31/8)+24 = 120 */
#define UF_OMCC_DOWNSTREAM 2U			/* STOCK */
#define UF_OMCC_REASON     229U			/* STOCK: opts2 bits 28:21 */

/* PON transmit, relative to the switch block. Every entry is STOCK, with
 * one exception: no source says that zero pages in use means that a stream
 * has sent or lost its last frame. That is a GUESS. */
#define UF_PON_DRAIN        0xf020f4U
#define UF_PON_DRAIN_QUEUE  (1U << 2)		/* index names a queue, not a T-CONT */
#define UF_PON_DRAIN_START  (1U << 1)
#define UF_PON_DRAIN_BUSY   (1U << 0)
#define UF_PON_DRAIN_POLLS  10000U		/* stock's limit, with no delay between reads */
#define UF_PON_PAGES_CMD    0xf02930U
#define UF_PON_PAGES_READ   (1U << 7)		/* stream ID in bits 6:0 */
#define UF_PON_PAGES_BUSY   (1U << 9)
#define UF_PON_PAGES        0xf02938U
#define UF_PON_PAGES_MASK   0x1fffU
#define UF_PON_PARKED_QUEUE 63U			/* T-CONT 15, queue 31 */
#define UF_PON_DS_QUEUES    3U			/* the field has two bits, stock rejects 3 */

static inline unsigned int uf_pon_drain_command(unsigned int queue)
{
	return (queue << 3) | UF_PON_DRAIN_QUEUE | UF_PON_DRAIN_START;
}

#endif
