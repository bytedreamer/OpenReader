/* OSDP Secure Channel 2 and the PQC pairing that keys it.
 *
 * OSDP-Embedded has renamed this OSDP 3, so its API is osdp3_*. This firmware
 * still says SC2 in its options, file names and logs.
 *
 * SC2 runs alongside SC1, not instead of it: the ACU chooses by the
 * Security Control Block it sends. What SC2 changes is where the key comes
 * from. SC1's comes from osdp_KEYSET, sent over a session that starts on
 * SCBK-D, which is a published key. SC2's comes from pairing: the PD and
 * the ACU authenticate each other's certificates with ML-DSA-44 and agree
 * a key over ML-KEM-768, so it never crosses the wire.
 *
 * The pairing key policy mirrors SC1's install-mode policy:
 *
 *   nothing stored     pairing is open; the first ACU to pair keys the PD.
 *                      Unless SC1 already holds a key: then, with
 *                      OPENREADER_SC2_DENY_REPAIR, pairing is refused.
 *   a key came back    SC2 answers on that key. With
 *                      OPENREADER_SC2_DENY_REPAIR, a second pairing is
 *                      refused, so nothing on the bus can displace it.
 *   stored, unreadable SC2 and pairing both stay off. Pairing over a key
 *                      store that looks damaged would let anyone who can
 *                      corrupt flash re-key the reader.
 *
 * It works both ways. A stored SC2 key, readable or not, stops the reader
 * answering SCBK-D on SC1. osdp_reader.c does that, from sc2_key_state().
 *
 * The physical key reset (key_reset.h) erases the paired key with the SC1
 * one and is the only way back from the last two states.
 *
 * sc2_bind() runs from osdp_reader_init(), before the OSDP task is created,
 * so it can't race with it. After that, every pairing call happens on the
 * OSDP task, inside osdp_pd_tick(), as osdp_reader.h requires. */
#ifndef SC2_H
#define SC2_H

#include "sc_key.h"

#include "osdp/osdp_pd.h"

#include <stdbool.h>

/* Bind SC2 and, if this build can, pairing. `cuid` is the PD's cUID, the
 * same eight bytes SC1 uses. `sc1_keyed` says whether anything is stored in
 * SC1's slot, readable or not. Call once the entropy source is on. */
void sc2_bind(osdp_pd_t *pd, const uint8_t cuid[OSDP3_CUID_LEN],
              bool sc1_keyed);

/* What SC2's slot of the key store holds. Valid after sc2_bind(), and it
 * changes to SC_KEY_LOADED when a pairing succeeds. */
sc_key_state_t sc2_key_state(void);

/* SC1 has just been keyed, so stop accepting pairing. Does nothing if the
 * reader is already paired, if pairing is already closed, or if
 * OPENREADER_SC2_DENY_REPAIR is off. Not from inside osdp_pd_tick(). */
void sc2_close_pairing(osdp_pd_t *pd);

#endif /* SC2_H */
