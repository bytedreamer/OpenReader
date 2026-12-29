#include "asym_port.h"
#include "rc522.h"

#include "esp_random.h"
#include "mbedtls/bignum.h"
#include "mbedtls/ecdsa.h"
#include "mbedtls/ecp.h"
#include "mbedtls/sha256.h"

#include <string.h>

/* ---- Crypto ------------------------------------------------------------
 *
 * mbedTLS, which ESP-IDF ships and which uses the C6's own accelerators
 * where it can.
 *
 * Verification operates only on public values — the key the card sent and
 * the signature over a nonce we chose — so unlike the card's signing half it
 * is not side-channel sensitive. The random path is the one that matters.
 */

static asymcred_status_t hal_sha256(void *user, const uint8_t *msg, size_t len,
                                    uint8_t out[ASYMCRED_SHA256_LEN])
{
    (void)user;
    return (mbedtls_sha256(msg, len, out, 0) == 0) ? ASYMCRED_OK
                                                   : ASYMCRED_ERR_NOT_SUPPORTED;
}

static asymcred_status_t hal_p256_verify(void *user,
                                         const uint8_t pub[ASYMCRED_P256_PUBKEY_LEN],
                                         const uint8_t digest[ASYMCRED_SHA256_LEN],
                                         const uint8_t sig[ASYMCRED_P256_SIG_LEN])
{
    (void)user;

    mbedtls_ecp_group grp;
    mbedtls_ecp_point Q;
    mbedtls_mpi       r;
    mbedtls_mpi       s;

    mbedtls_ecp_group_init(&grp);
    mbedtls_ecp_point_init(&Q);
    mbedtls_mpi_init(&r);
    mbedtls_mpi_init(&s);

    /* Anything short of a valid signature over a valid point is the same
     * answer to the caller — the credential is refused — so the failures
     * funnel to one status rather than being classified. The distinction
     * that matters is between this and a plumbing error, and there is no
     * plumbing error here that is not also a refusal. */
    asymcred_status_t st = ASYMCRED_ERR_BAD_SIGNATURE;

    if (mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
        mbedtls_ecp_point_read_binary(&grp, &Q, pub,
                                      ASYMCRED_P256_PUBKEY_LEN) == 0 &&
        /* The card sent this point; nothing has checked it is on the curve.
         * mbedtls_ecdsa_verify would reject an off-curve point anyway, but
         * saying so explicitly is what the HAL contract asks for. */
        mbedtls_ecp_check_pubkey(&grp, &Q) == 0 &&
        mbedtls_mpi_read_binary(&r, sig, 32) == 0 &&
        mbedtls_mpi_read_binary(&s, &sig[32], 32) == 0 &&
        mbedtls_ecdsa_verify(&grp, digest, ASYMCRED_SHA256_LEN,
                             &Q, &r, &s) == 0) {
        st = ASYMCRED_OK;
    }

    mbedtls_mpi_free(&s);
    mbedtls_mpi_free(&r);
    mbedtls_ecp_point_free(&Q);
    mbedtls_ecp_group_free(&grp);
    return st;
}

static asymcred_status_t hal_rand(void *user, uint8_t *out, size_t len)
{
    (void)user;
    esp_fill_random(out, len);
    return ASYMCRED_OK;
}

static const asymcred_crypto_t s_crypto = {
    .sha256            = hal_sha256,
    .ecdsa_p256_verify = hal_p256_verify,
    .rand_bytes        = hal_rand,
    .user              = NULL,
};

const asymcred_crypto_t *asym_crypto(void)
{
    return &s_crypto;
}

/* ---- Card transport ------------------------------------------------------ */

/* AsymCred is a step machine and does no I/O of its own, so this is the
 * blocking transceive it wraps: hand the C-APDU to the ISO-DEP layer, hand
 * the R-APDU back. */
asymcred_status_t asym_transceive(void *user,
                                  const uint8_t *cmd, size_t cmd_len,
                                  uint8_t *rsp, size_t rsp_cap,
                                  size_t *rsp_len)
{
    (void)user;

    const esp_err_t err = rc522_iso_dep_transceive(cmd, cmd_len, rsp, rsp_cap,
                                                   rsp_len);
    if (err == ESP_ERR_INVALID_SIZE) {
        return ASYMCRED_ERR_BUFFER_TOO_SMALL;
    }
    return (err == ESP_OK) ? ASYMCRED_OK : ASYMCRED_ERR_TRUNCATED;
}

/* ---- Kconfig values ------------------------------------------------------ */

bool asym_parse_hex(const char *hex, uint8_t *out, size_t bytes)
{
    if (hex == NULL || strlen(hex) != bytes * 2U) {
        return false;
    }
    for (size_t i = 0U; i < bytes; i++) {
        uint8_t v = 0U;
        for (int half = 0; half < 2; half++) {
            const char c = hex[i * 2U + (size_t)half];
            uint8_t    n;
            if (c >= '0' && c <= '9')      { n = (uint8_t)(c - '0'); }
            else if (c >= 'a' && c <= 'f') { n = (uint8_t)(c - 'a' + 10); }
            else if (c >= 'A' && c <= 'F') { n = (uint8_t)(c - 'A' + 10); }
            else                           { return false; }
            v = (uint8_t)((v << 4) | n);
        }
        out[i] = v;
    }
    return true;
}
