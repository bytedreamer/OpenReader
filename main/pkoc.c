#include "pkoc.h"
#include "asym_port.h"
#include "entropy.h"

#include "asymcred/asymcred_pkoc.h"
#include "asymcred/asymcred_apdu.h"

#include "esp_log.h"
#include "sdkconfig.h"

#include <string.h>

static const char *TAG = "pkoc";

/* ---- Reader identity ---------------------------------------------------- */

/* The 32 bytes AUTHENTICATE carries: a 16-byte site key identifier followed
 * by a 16-byte reader location identifier. Both come from Kconfig as hex.
 *
 * The card is not required to do anything with them and the Z-bit applet
 * ignores them, so an all-zero default is honest rather than lazy: it says
 * this reader has not been assigned a site. Fill them in when the access
 * control system issues you one. */
static asymcred_pkoc_config_t s_config;

/* Versions this reader can actually speak, most preferred first. Being
 * explicit rather than passing NULL matters: NULL means "take whatever the
 * card lists first", which would have this reader agree to a version of the
 * protocol it does not implement. */
static const uint16_t kVersions[] = {
    ASYMCRED_PKOC_VERSION_1_1,
    ASYMCRED_PKOC_VERSION_1_0,
};

#if CONFIG_OPENREADER_PKOC_CRED_256
#define CRED_SIZE  ASYMCRED_PKOC_CRED_256BIT
#define CRED_WIDTH "256"
#elif CONFIG_OPENREADER_PKOC_CRED_75
#define CRED_SIZE  ASYMCRED_PKOC_CRED_75BIT
#define CRED_WIDTH "75"
#else
#define CRED_SIZE  ASYMCRED_PKOC_CRED_64BIT
#define CRED_WIDTH "64"
#endif

/* A malformed identifier is a warning and zeros, not a failure: a reader that
 * refused to come up over a typo in a value the card ignores would be trading
 * a working door for a cosmetic fault. */
esp_err_t pkoc_init(void)
{
    memset(&s_config, 0, sizeof(s_config));

    uint8_t site[ASYMCRED_PKOC_SITE_ID_LEN];
    uint8_t location[ASYMCRED_PKOC_LOCATION_ID_LEN];

    if (!asym_parse_hex(CONFIG_OPENREADER_PKOC_SITE_ID, site, sizeof(site))) {
        ESP_LOGW(TAG, "site identifier is not %u hex characters; sending "
                      "zeros", (unsigned)(sizeof(site) * 2U));
        memset(site, 0, sizeof(site));
    }
    if (!asym_parse_hex(CONFIG_OPENREADER_PKOC_LOCATION_ID, location,
                        sizeof(location))) {
        ESP_LOGW(TAG, "location identifier is not %u hex characters; sending "
                      "zeros", (unsigned)(sizeof(location) * 2U));
        memset(location, 0, sizeof(location));
    }
    (void)asymcred_pkoc_make_reader_id(site, location, s_config.reader_id);

    s_config.supported_versions      = kVersions;
    s_config.supported_version_count = sizeof(kVersions) / sizeof(kVersions[0]);

    /* Spelled out rather than assigned from the symbol: Kconfig does not
     * define a bool that is off, so the obvious assignment compiles only in
     * the configuration where it does not matter. */
#ifdef CONFIG_OPENREADER_PKOC_REQUIRE_SIGNATURE
    s_config.require_signature = true;
#else
    s_config.require_signature = false;
#endif

    /* The transaction identifier is the only thing making the card's
     * signature fresh, so where it comes from is the security of the whole
     * scheme rather than a detail. */
    entropy_enable();

    if (!s_config.require_signature) {
        ESP_LOGW(TAG, "SIGNATURE VERIFICATION IS OFF. Every public key a "
                      "card offers will be reported to the ACU unchecked, "
                      "including a replayed one. Enrolment and bench use "
                      "only — never a door.");
    }

    ESP_LOGI(TAG, "PKOC ready: %s-bit credentials, signature %s",
             CRED_WIDTH,
             s_config.require_signature ? "verified" : "NOT VERIFIED");
    return ESP_OK;
}

/* ---- The transaction ---------------------------------------------------- */

esp_err_t pkoc_read(credential_t *out)
{
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    asymcred_pkoc_t        pkoc;
    asymcred_pkoc_result_t res;

    asymcred_status_t st = asymcred_pkoc_begin(&pkoc, &s_config,
                                              asym_crypto());
    if (st != ASYMCRED_OK) {
        ESP_LOGE(TAG, "could not start a transaction (%d)", (int)st);
        return PKOC_ERR_TRANSACTION;
    }

    st = asymcred_pkoc_run(&pkoc, asym_transceive, NULL, &res);
    if (st != ASYMCRED_OK) {
        const uint16_t sw = asymcred_pkoc_card_sw(&pkoc);

        switch (st) {
        case ASYMCRED_ERR_NO_APPLET:
            /* SELECT was refused: a smart card, but not a PKOC one. */
            ESP_LOGD(TAG, "no PKOC applet (SW %04X)", sw);
            return PKOC_ERR_NO_APPLET;

        case ASYMCRED_ERR_BAD_SIGNATURE:
            /* The exchange completed and the maths did not. This is the one
             * failure that is about the credential rather than the link, and
             * the only one that must never fall back to reporting a UID: a
             * card that cannot prove it holds the private key has told us
             * nothing, and reporting the UID it also carries would hand the
             * ACU something to make a decision on. */
            ESP_LOGW(TAG, "PKOC signature did NOT verify — credential "
                          "refused");
            return PKOC_ERR_BAD_SIGNATURE;

        case ASYMCRED_ERR_VERSION:
            ESP_LOGW(TAG, "no PKOC version in common with this card");
            return PKOC_ERR_TRANSACTION;

        default:
            /* Overwhelmingly a card pulled off the antenna partway through.
             * A PKOC exchange is several round trips and a signature, so it
             * is long enough to be interrupted by an ordinary human hand. */
            ESP_LOGD(TAG, "transaction failed (%d, SW %04X)", (int)st, sw);
            return PKOC_ERR_TRANSACTION;
        }
    }

    memset(out, 0, sizeof(*out));

    size_t written = 0U;
    size_t bits    = 0U;
    st = asymcred_pkoc_credential(res.public_key, CRED_SIZE, out->bytes,
                                  sizeof(out->bytes), &written, &bits);
    if (st != ASYMCRED_OK) {
        ESP_LOGE(TAG, "credential derivation failed (%d)", (int)st);
        return PKOC_ERR_TRANSACTION;
    }

    out->kind      = CREDENTIAL_PKOC;
    out->len       = (uint8_t)written;
    out->bit_count = (uint16_t)bits;
    out->verified  = res.signature_verified;

    ESP_LOGI(TAG, "PKOC v%u.%u verified, %u-bit credential",
             (unsigned)(res.version >> 8), (unsigned)(res.version & 0xFFU),
             (unsigned)bits);
    return ESP_OK;
}
