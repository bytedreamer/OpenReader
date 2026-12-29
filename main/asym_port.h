/* What the AsymCred library needs from this board.
 *
 * AsymCred does no I/O and vendors no crypto. PKOC and LEAF Verified need the
 * same things from their host: SHA-256, an ECDSA P-256 verification, a CSPRNG
 * and a way to exchange an APDU with the card. This is where they come from.
 */
#ifndef ASYM_PORT_H
#define ASYM_PORT_H

#include "asymcred/asymcred_crypto.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The crypto primitives, bound to mbedTLS and the hardware RNG. Call
 * entropy_enable() before the first transaction. */
const asymcred_crypto_t *asym_crypto(void);

/* AsymCred's transceive callback, over the ISO-DEP link to the card that
 * rc522_iso_dep_activate() last brought up. `user` is unused. */
asymcred_status_t asym_transceive(void *user,
                                  const uint8_t *cmd, size_t cmd_len,
                                  uint8_t *rsp, size_t rsp_cap,
                                  size_t *rsp_len);

/* Parse exactly `bytes` bytes of hex, for values that come from Kconfig.
 * Returns false on anything malformed. */
bool asym_parse_hex(const char *hex, uint8_t *out, size_t bytes);

#endif /* ASYM_PORT_H */
