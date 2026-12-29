#include "leaf.h"
#include "asym_port.h"
#include "entropy.h"

#include "asymcred/asymcred_leaf.h"

#include "esp_log.h"
#include "sdkconfig.h"

#include <inttypes.h>
#include <string.h>

static const char *TAG = "leaf";

/* The CAs a card's certificate may be signed by: NXP's production CA always,
 * and one test root if this build names one. */
enum { ANCHOR_NXP = 0, ANCHOR_TEST, ANCHOR_MAX };

static uint8_t s_anchors[ANCHOR_MAX][ASYMCRED_P256_PUBKEY_LEN];
static size_t  s_anchor_count;

/* Where the card's certificate is assembled. Static because it is 1 KB, and
 * only the card task ever reads a card. */
static uint8_t s_cert[ASYMCRED_LEAF_CERT_BUF_LEN];

void leaf_init(void)
{
    entropy_enable();

    memcpy(s_anchors[ANCHOR_NXP], asymcred_leaf_anchor_nxp_e200,
           ASYMCRED_P256_PUBKEY_LEN);
    s_anchor_count = 1U;

    const char *const test = CONFIG_OPENREADER_LEAF_TEST_ANCHOR;
    if (test[0] != '\0') {
        uint8_t *const point = s_anchors[ANCHOR_TEST];

        if (asym_parse_hex(test, point, ASYMCRED_P256_PUBKEY_LEN) &&
            point[0] == 0x04U) {
            s_anchor_count = 2U;
            ESP_LOGW(TAG, "A LEAF TEST ROOT IS TRUSTED. Whoever holds its "
                          "private key can issue any Open ID and this reader "
                          "will report it. Bench use only — never a door.");
        } else {
            ESP_LOGE(TAG, "the LEAF test root is not a %u-character hex "
                          "point starting 04; ignoring it",
                     (unsigned)(ASYMCRED_P256_PUBKEY_LEN * 2U));
        }
    }

    ESP_LOGI(TAG, "LEAF Verified ready: %u trust anchor%s",
             (unsigned)s_anchor_count, s_anchor_count == 1U ? "" : "s");
}

/* Say why a transaction ended early, and decide what kind of ending it was.
 *
 * Once a card has accepted SelectApplication it is a LEAF card, and every
 * failure after that reports nothing, including one that is only a card
 * leaving the field. Nothing else will tell the person holding it why, so all
 * of them are warnings. */
static esp_err_t failure(const asymcred_leaf_t *leaf, asymcred_status_t st)
{
    const uint16_t sw = asymcred_leaf_card_sw(leaf);

    /* No status word at all means nothing ever answered SelectApplication,
     * so nothing is known about this card. */
    if (st == ASYMCRED_ERR_NO_APPLET || sw == 0U) {
        ESP_LOGD(TAG, "no LEAF application (SW %04X)", sw);
        return LEAF_ERR_NO_APPLET;
    }

    switch (st) {
    case ASYMCRED_ERR_UNTRUSTED:
        ESP_LOGW(TAG, "LEAF card refused: no CA this reader trusts signed "
                      "its certificate");
        break;

    case ASYMCRED_ERR_BAD_SIGNATURE:
        ESP_LOGW(TAG, "LEAF card refused: it could not prove it holds the "
                      "key its certificate names");
        break;

    case ASYMCRED_ERR_BAD_CERT:
        ESP_LOGW(TAG, "LEAF card refused: its certificate is outside the "
                      "LEAF profile");
        break;

    default:
        ESP_LOGW(TAG, "LEAF transaction did not finish (status %d, last SW "
                      "%04X); hold the card still and present it again",
                 (int)st, sw);
        break;
    }
    return LEAF_ERR_REFUSED;
}

esp_err_t leaf_read(credential_t *out)
{
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    const asymcred_leaf_config_t config = {
        /* The cast adds const to the array's elements, which C will not do
         * implicitly through a pointer to an array. */
        .trust_anchors =
            (const uint8_t (*)[ASYMCRED_P256_PUBKEY_LEN])s_anchors,
        .trust_anchor_count = s_anchor_count,
        .cert_buf           = s_cert,
        .cert_cap           = sizeof(s_cert),
    };
    asymcred_leaf_t        leaf;
    asymcred_leaf_result_t res;

    asymcred_status_t st = asymcred_leaf_begin(&leaf, &config, asym_crypto());
    if (st != ASYMCRED_OK) {
        /* Only a missing leaf_init() gets here. The card has not been asked
         * anything yet, so it is still anybody's. */
        ESP_LOGE(TAG, "could not start a transaction (%d)", (int)st);
        return LEAF_ERR_NO_APPLET;
    }

    st = asymcred_leaf_run(&leaf, asym_transceive, NULL, &res);
    if (st != ASYMCRED_OK) {
        return failure(&leaf, st);
    }

    memset(out, 0, sizeof(*out));

    size_t written = 0U;
    size_t bits    = 0U;
    st = asymcred_leaf_w40(res.open_id, out->bytes, sizeof(out->bytes),
                           &written, &bits);
    if (st != ASYMCRED_OK) {
        ESP_LOGE(TAG, "W40-2 encoding failed (%d)", (int)st);
        return LEAF_ERR_REFUSED;
    }

    out->kind      = CREDENTIAL_LEAF;
    out->len       = (uint8_t)written;
    out->bit_count = (uint16_t)bits;
    out->verified  = true;

    if (res.anchor_index == ANCHOR_TEST) {
        ESP_LOGW(TAG, "this card was issued by the TEST ROOT");
    }
    ESP_LOGI(TAG, "LEAF Verified: %u-byte certificate and card signature "
                  "both verified", (unsigned)res.certificate_len);
    ESP_LOGD(TAG, "Open ID %" PRIu64, res.open_id);
    return ESP_OK;
}
