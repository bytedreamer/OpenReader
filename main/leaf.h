/* LEAF Verified at the reader: the LEAF Community's asymmetric credential, on
 * MIFARE DUOX cards.
 *
 * The card holds a P-256 key and an X.509 certificate for it, signed by the
 * LEAF CA. The certificate names the cardholder's Open ID, a number below
 * 2^38, and that number is the credential. It goes to the ACU as 40 bits, in
 * the W40-2 format the LEAF onboarding guide specifies.
 *
 * Two signatures stand between a card and a credential: the CA's over the
 * certificate, and the card's over a challenge this reader draws. The
 * certificate alone proves nothing, because anyone can read it off a card and
 * copy it. AsymCred withholds the Open ID until both have verified.
 *
 * Not LEAF Universal, the older symmetric scheme on DESFire. This reader holds
 * no keys and cannot read those.
 */
#ifndef LEAF_H
#define LEAF_H

#include "credential.h"
#include "esp_err.h"

/* The two ways to end without a credential. The caller has to tell them
 * apart: the first is an ordinary card, and the second must never fall back
 * to anything. */
#define LEAF_ERR_BASE      0x9100
#define LEAF_ERR_NO_APPLET (LEAF_ERR_BASE + 1)  /* not a LEAF Verified card */
#define LEAF_ERR_REFUSED   (LEAF_ERR_BASE + 2)  /* one, but not proven      */

/* Load the trust anchors. Call once, before any card is polled. */
void leaf_init(void);

/* Run one LEAF Verified transaction against the card that
 * rc522_iso_dep_activate() just brought up.
 *
 * Run it before anything that sends an ISO SELECT. A LEAF reader never sends
 * one, so on a JavaCard the LEAF applet has to be the default-selected one,
 * and selecting another applet first hides it.
 *
 *   ESP_OK              `out` holds a verified credential
 *   LEAF_ERR_NO_APPLET  not a LEAF Verified card; try something else
 *   LEAF_ERR_REFUSED    it is one and did not prove itself, or left the field
 *                       partway through. The log says which. Report nothing.
 */
esp_err_t leaf_read(credential_t *out);

#endif /* LEAF_H */
