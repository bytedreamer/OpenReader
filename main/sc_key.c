#include "sc_key.h"

#include "osdp/osdp_sc.h"       /* OSDP_SC_KEY_LEN — checked against ours */
#if CONFIG_OPENREADER_SC2
#include "osdp/osdp3.h"      /* OSDP3_KEY_LEN — likewise */
#endif

#include "esp_efuse.h"
#include "esp_hmac.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_random.h"
#include "mbedtls/gcm.h"
#include "nvs.h"
#include "nvs_flash.h"

#include <string.h>

static const char *TAG = "sc_key";

/* Its own namespace rather than a key in a shared one. The SCBK is the only
 * secret this firmware holds, and keeping it in a namespace nothing else
 * opens means nvs_erase_all() somewhere else can never take it out from
 * under the reader. */
#define NVS_NAMESPACE "openreader_sc"
#define NVS_KEY_SCBK  "scbk"
#define NVS_KEY_SCBK2 "scbk2"     /* the SC2 key pairing derived            */

/* The two blob shapes. The first byte says which, so a device whose eFuse
 * key was burned after deployment can still read what it wrote before. */
#define BLOB_PLAIN 0x01U   /* [kind][key]                                  */
#define BLOB_EFUSE 0x02U   /* [kind][nonce 12][tag 16][ciphertext]         */

#define GCM_NONCE_LEN 12U
#define GCM_TAG_LEN   16U
#define KEK_LEN       32U   /* HMAC-SHA256 output, used as an AES-256 key  */

#define BLOB_PLAIN_LEN(n) (1U + (n))
#define BLOB_EFUSE_LEN(n) (1U + GCM_NONCE_LEN + GCM_TAG_LEN + (n))

/* The longest key held, which sizes every blob buffer. */
#define KEY_MAX 32U

/* One stored key. SC1's SCBK and SC2's share every step of sealing and
 * storing, and differ only in where they live and how long they are.
 *
 * Swapping one key's blob into the other's NVS entry does not get past the
 * checks. The two lengths differ, so the length check in blob_open() rejects
 * the swapped blob before its tag is even tried. */
typedef struct {
    const char *nvs_key;
    size_t      len;
    const char *name;   /* for the log */
} slot_t;

static const slot_t SLOT_SC1 = { NVS_KEY_SCBK, SC_KEY_LEN, "SCBK" };
#if CONFIG_OPENREADER_SC2
static const slot_t SLOT_SC2 = { NVS_KEY_SCBK2, SC2_KEY_LEN, "SC2 SCBK" };
#endif

/* Domain separation for the KEK derivation.
 *
 * The eFuse block is a general-purpose HMAC key that other subsystems could
 * legitimately want to use — JTAG re-enablement and the Digital Signature
 * peripheral both consume one. Deriving through a fixed, purpose-naming
 * string means this module's wrapping key cannot collide with anything
 * else's, and the version in it means a future change of scheme does not
 * silently produce the same KEK for a different format. Change the string
 * and every previously stored blob stops opening — which is why it is a
 * constant here and not a configurable. */
static const char KEK_LABEL[] = "OpenReader SCBK wrap v1";

_Static_assert(SC_KEY_LEN == OSDP_SC_KEY_LEN,
               "sc_key.h's SC_KEY_LEN has drifted from the library's "
               "OSDP_SC_KEY_LEN");
#if CONFIG_OPENREADER_SC2
_Static_assert(SC2_KEY_LEN == OSDP3_KEY_LEN,
               "sc_key.h's SC2_KEY_LEN has drifted from the library's "
               "OSDP3_KEY_LEN");
_Static_assert(SC2_KEY_LEN <= KEY_MAX, "KEY_MAX no longer fits SC2's key");
#endif
_Static_assert(SC_KEY_LEN <= KEY_MAX, "KEY_MAX no longer fits SC1's key");

static bool              s_ready;
static bool              s_have_efuse;
static esp_efuse_block_t s_efuse_block;

/* ---- The wrapping key --------------------------------------------------- */

/* Derive the key-encryption key from the eFuse block.
 *
 * esp_hmac_calculate drives the HMAC peripheral in "upstream" mode: the
 * hardware reads the eFuse key internally and returns only the MAC. The key
 * itself never appears on a bus this CPU can see, which is the entire reason
 * this is worth doing rather than keeping a wrapping key in the image.
 *
 * The KEK is a stack buffer in every caller and is wiped there. It has a
 * lifetime of one AES-GCM operation by design — there is no cached copy for
 * an attacker with a memory dump to find, and re-deriving it costs a few
 * microseconds of a peripheral that exists for this. */
static esp_err_t derive_kek(uint8_t kek[KEK_LEN])
{
    if (!s_have_efuse) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    /* The label's terminating NUL is deliberately excluded: what is hashed
     * is the 23 characters, not a C implementation detail. */
    return esp_hmac_calculate((hmac_key_id_t)(s_efuse_block - EFUSE_BLK_KEY0),
                              KEK_LABEL, sizeof(KEK_LABEL) - 1U, kek);
}

/* AES-256-GCM in one direction or the other. Split out because wrap and
 * unwrap differ in three lines and share every opportunity to get the
 * lengths wrong.
 *
 * Both authenticate the blob's kind byte as additional data. It is not
 * secret and it is already stored in the clear, so authenticating it costs
 * nothing and buys the guarantee that a blob relabelled from BLOB_EFUSE to
 * BLOB_PLAIN — or the reverse — fails its tag rather than being opened as
 * something it is not. */
static esp_err_t gcm_seal(const uint8_t kek[KEK_LEN],
                          const uint8_t nonce[GCM_NONCE_LEN],
                          const uint8_t *plain, size_t len,
                          uint8_t *cipher, uint8_t tag[GCM_TAG_LEN])
{
    const uint8_t aad = BLOB_EFUSE;
    mbedtls_gcm_context ctx;
    mbedtls_gcm_init(&ctx);

    esp_err_t err = ESP_FAIL;
    if (mbedtls_gcm_setkey(&ctx, MBEDTLS_CIPHER_ID_AES, kek,
                           KEK_LEN * 8U) == 0 &&
        mbedtls_gcm_crypt_and_tag(&ctx, MBEDTLS_GCM_ENCRYPT, len,
                                  nonce, GCM_NONCE_LEN, &aad, 1U,
                                  plain, cipher, GCM_TAG_LEN, tag) == 0) {
        err = ESP_OK;
    }
    mbedtls_gcm_free(&ctx);
    return err;
}

static esp_err_t gcm_open(const uint8_t kek[KEK_LEN],
                          const uint8_t nonce[GCM_NONCE_LEN],
                          const uint8_t tag[GCM_TAG_LEN],
                          const uint8_t *cipher, size_t len,
                          uint8_t *plain)
{
    const uint8_t aad = BLOB_EFUSE;
    mbedtls_gcm_context ctx;
    mbedtls_gcm_init(&ctx);

    /* auth_decrypt, not decrypt-then-compare: it checks the tag in constant
     * time and writes nothing when the check fails, so a corrupted blob
     * cannot leave a half-decrypted key in the caller's buffer. */
    esp_err_t err = ESP_FAIL;
    if (mbedtls_gcm_setkey(&ctx, MBEDTLS_CIPHER_ID_AES, kek,
                           KEK_LEN * 8U) == 0 &&
        mbedtls_gcm_auth_decrypt(&ctx, len, nonce, GCM_NONCE_LEN,
                                 &aad, 1U, tag, GCM_TAG_LEN,
                                 cipher, plain) == 0) {
        err = ESP_OK;
    }
    mbedtls_gcm_free(&ctx);
    return err;
}

/* ---- Blob assembly ------------------------------------------------------ */

/* Build the blob that goes into NVS, in whichever shape this device can
 * manage. `out` must hold BLOB_EFUSE_LEN(KEY_MAX); `*len` receives what was
 * used. */
static esp_err_t blob_seal(const uint8_t *key, size_t key_len,
                           uint8_t *out, size_t *len)
{
    if (!s_have_efuse) {
        out[0] = BLOB_PLAIN;
        memcpy(&out[1], key, key_len);
        *len = BLOB_PLAIN_LEN(key_len);
        return ESP_OK;
    }

    uint8_t kek[KEK_LEN];
    esp_err_t err = derive_kek(kek);
    if (err != ESP_OK) {
        return err;
    }

    out[0] = BLOB_EFUSE;
    uint8_t *nonce  = &out[1];
    uint8_t *tag    = &out[1 + GCM_NONCE_LEN];
    uint8_t *cipher = &out[1 + GCM_NONCE_LEN + GCM_TAG_LEN];

    /* A fresh nonce on every write. GCM's failure mode for a repeated
     * nonce under the same key is catastrophic — two ciphertexts under one
     * (key, nonce) leak their XOR and forge-enable the whole stream — and
     * the KEK here never changes, so the nonce is the only thing standing
     * between two rotations of the same reader's key. esp_fill_random is
     * the hardware RNG. */
    esp_fill_random(nonce, GCM_NONCE_LEN);

    err = gcm_seal(kek, nonce, key, key_len, cipher, tag);
    memset(kek, 0, sizeof(kek));
    if (err != ESP_OK) {
        memset(out, 0, BLOB_EFUSE_LEN(key_len));
        return err;
    }
    *len = BLOB_EFUSE_LEN(key_len);
    return ESP_OK;
}

/* The inverse. Returns ESP_ERR_INVALID_STATE for a blob this device cannot
 * open — which the caller must report as a fault, never as "unkeyed". */
static esp_err_t blob_open(const uint8_t *blob, size_t len,
                           uint8_t *key, size_t key_len)
{
    if (len == BLOB_PLAIN_LEN(key_len) && blob[0] == BLOB_PLAIN) {
        memcpy(key, &blob[1], key_len);
        return ESP_OK;
    }
    if (len != BLOB_EFUSE_LEN(key_len) || blob[0] != BLOB_EFUSE) {
        ESP_LOGE(TAG, "stored key blob is malformed (%u bytes, kind 0x%02X)",
                 (unsigned)len, (unsigned)blob[0]);
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t kek[KEK_LEN];
    if (derive_kek(kek) != ESP_OK) {
        /* A wrapped blob on a device with no HMAC eFuse block. Either the
         * flash has been moved to a different chip, or this one was
         * provisioned and then somehow reverted — the second is impossible,
         * eFuses do not un-burn, which makes the first the answer. */
        ESP_LOGE(TAG, "the stored key is wrapped to an eFuse this chip does "
                      "not have — flash from a different device?");
        return ESP_ERR_INVALID_STATE;
    }

    const esp_err_t err = gcm_open(kek, &blob[1], &blob[1 + GCM_NONCE_LEN],
                                   &blob[1 + GCM_NONCE_LEN + GCM_TAG_LEN],
                                   key_len, key);
    memset(kek, 0, sizeof(kek));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "the stored key failed its authentication tag — the "
                      "blob is corrupt or was written by another device");
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

/* ---- NVS ---------------------------------------------------------------- */

static esp_err_t write_blob(const slot_t *slot, const uint8_t *blob,
                            size_t len)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_blob(h, slot->nvs_key, blob, len);
    if (err == ESP_OK) {
        /* Commit inside the same handle, before returning success. The
         * caller's next act is to tell the ACU the key took. */
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

/* ---- Clearing what NVS leaves behind ------------------------------------ */

/* NVS never overwrites an old value. It marks the entry erased and leaves
 * the data in flash until the whole page is recycled, which with this little
 * stored may never happen. A key that was rotated, rewrapped or reset would
 * stay readable with esptool.
 *
 * So write zeros over every erased entry. Flash bits can be cleared without
 * erasing the sector, so nothing live is ever moved or at risk: a power cut
 * part way through leaves only entries for the next boot to finish. NVS does
 * not read an erased entry's data. ESP-IDF's nvs_purge_all() works the same
 * way, but v5.5 does not have it.
 *
 * The layout is the one ESP-IDF documents: 4 KB pages, each a 32-byte header,
 * a 32-byte table with two bits per entry, then 126 entries of 32 bytes. */
#define NVS_PAGE_LEN      4096U
#define NVS_HEADER_LEN    32U
#define NVS_ENTRY_LEN     32U
#define NVS_ENTRIES       126U
#define NVS_ENTRY_ERASED  0U            /* both table bits cleared          */

#define NVS_PAGE_ACTIVE   0xFFFFFFFEU   /* the only page states with live   */
#define NVS_PAGE_FULL     0xFFFFFFFCU   /* data in them                     */
#define NVS_PAGE_FREEING  0xFFFFFFF8U
#define NVS_OLDEST_FORMAT 0xFFU         /* the version byte counts down     */
#define NVS_NEWEST_FORMAT 0xFEU

static bool all_bytes(const uint8_t *p, size_t len, uint8_t value)
{
    while (len > 0U && *p == value) {
        p++;
        len--;
    }
    return len == 0U;
}

static esp_err_t clear_page(const esp_partition_t *part, size_t page)
{
    uint8_t head[NVS_HEADER_LEN + NVS_ENTRY_LEN];   /* header, then table */
    esp_err_t err = esp_partition_read_raw(part, page, head, sizeof(head));
    if (err != ESP_OK) {
        return err;
    }

    uint32_t state;
    memcpy(&state, head, sizeof(state));
    const bool in_use = state == NVS_PAGE_ACTIVE || state == NVS_PAGE_FULL ||
                        state == NVS_PAGE_FREEING;
    if (in_use && head[8] != NVS_OLDEST_FORMAT &&
        head[8] != NVS_NEWEST_FORMAT) {
        return ESP_ERR_NOT_SUPPORTED;   /* not a table this code can read */
    }

    for (size_t i = 0; i < NVS_ENTRIES; i++) {
        const uint8_t bits =
            (head[NVS_HEADER_LEN + i / 4U] >> (i % 4U * 2U)) & 3U;
        if (in_use && bits != NVS_ENTRY_ERASED) {
            continue;
        }

        /* Skip what is already blank or cleared, so this writes to flash
         * only when there is something to remove. */
        const size_t at = page + sizeof(head) + i * NVS_ENTRY_LEN;
        uint8_t entry[NVS_ENTRY_LEN];
        err = esp_partition_read_raw(part, at, entry, sizeof(entry));
        if (err == ESP_OK && !all_bytes(entry, sizeof(entry), 0x00U) &&
            !all_bytes(entry, sizeof(entry), 0xFFU)) {
            memset(entry, 0, sizeof(entry));
            err = esp_partition_write_raw(part, at, entry, sizeof(entry));
        }
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

static esp_err_t clear_old_keys(void)
{
    const esp_partition_t *part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS,
        NVS_DEFAULT_PART_NAME);
    esp_err_t err = (part != NULL) ? ESP_OK : ESP_ERR_NOT_FOUND;

    for (size_t page = 0; err == ESP_OK && page < part->size;
         page += NVS_PAGE_LEN) {
        err = clear_page(part, page);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "could not clear old keys out of flash (%s); one may "
                      "still be readable with esptool", esp_err_to_name(err));
    }
    return err;
}

/* ---- Public ------------------------------------------------------------- */

esp_err_t sc_key_init(void)
{
    /* Which eFuse block, if any, has been burned for HMAC-upstream use.
     * Discovered rather than configured: the block number is a fact about
     * the chip in front of us, and a build-time constant that disagreed
     * with it would fail as an unreadable key rather than as a mismatch. */
    s_have_efuse = esp_efuse_find_purpose(ESP_EFUSE_KEY_PURPOSE_HMAC_UP,
                                          &s_efuse_block);
    s_ready = true;

    if (s_have_efuse) {
        ESP_LOGI(TAG, "SCBK store: wrapped under eFuse BLOCK_KEY%d "
                      "(HMAC upstream)",
                 (int)(s_efuse_block - EFUSE_BLK_KEY0));
    } else {
        /* ESP_LOGE, every boot, unconditionally. This is the one condition
         * in which the reader's only secret is sitting in readable flash,
         * and a warning that scrolls past once is not proportionate to
         * that. */
        ESP_LOGE(TAG, "SCBK store: NO eFuse HMAC key burned — the Secure "
                      "Channel key is stored in the clear and can be read "
                      "off this board with esptool. See sc_key.h.");
    }

    /* Finishes a clear that lost power, and cleans up after firmware that
     * did not do it. A store that would not initialise is left alone. */
    nvs_stats_t stats;
    if (nvs_get_stats(NULL, &stats) == ESP_OK) {
        (void)clear_old_keys();
    }
    return ESP_OK;
}

static esp_err_t slot_store(const slot_t *slot, const uint8_t *key);

static sc_key_state_t slot_load(const slot_t *slot, uint8_t *key)
{
    memset(key, 0, slot->len);
    if (!s_ready) {
        return SC_KEY_UNREADABLE;
    }

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return SC_KEY_NONE;   /* the namespace has never been written */
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "could not open the key store: %s",
                 esp_err_to_name(err));
        return SC_KEY_UNREADABLE;
    }

    uint8_t blob[BLOB_EFUSE_LEN(KEY_MAX)];
    size_t  len = sizeof(blob);
    err = nvs_get_blob(h, slot->nvs_key, blob, &len);
    nvs_close(h);

    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return SC_KEY_NONE;   /* nothing stored in this slot */
    }
    if (err != ESP_OK) {
        /* Includes ESP_ERR_NVS_INVALID_LENGTH, which means something is
         * stored that is larger than any blob this firmware writes. Stored
         * and unreadable is a fault, not an absence. */
        ESP_LOGE(TAG, "could not read the stored %s: %s", slot->name,
                 esp_err_to_name(err));
        return SC_KEY_UNREADABLE;
    }

    if (blob_open(blob, len, key, slot->len) != ESP_OK) {
        memset(key, 0, slot->len);
        return SC_KEY_UNREADABLE;
    }

    /* Upgrade in place: a key stored in the clear on a device that has since
     * had its eFuse block burned gets rewrapped now. Burning the eFuse after
     * deployment is otherwise a promise that only applies to the next key
     * rotation, which is not what anyone doing it believes they are getting.
     *
     * A failure here is not fatal — the key is in hand and the reader should
     * still come up — so it is reported and stepped over. */
    if (blob[0] == BLOB_PLAIN && s_have_efuse) {
        ESP_LOGW(TAG, "rewrapping the stored %s under the eFuse HMAC block",
                 slot->name);
        if (slot_store(slot, key) != ESP_OK) {
            ESP_LOGE(TAG, "rewrap failed; the %s remains stored in the clear",
                     slot->name);
        }
    }

    memset(blob, 0, sizeof(blob));
    return SC_KEY_LOADED;
}

static esp_err_t slot_store(const slot_t *slot, const uint8_t *key)
{
    if (!s_ready || key == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t blob[BLOB_EFUSE_LEN(KEY_MAX)];
    size_t  len = 0;

    esp_err_t err = blob_seal(key, slot->len, blob, &len);
    if (err == ESP_OK) {
        err = write_blob(slot, blob, len);
    }
    memset(blob, 0, sizeof(blob));

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "storing the new %s failed: %s", slot->name,
                 esp_err_to_name(err));
        return err;
    }
    /* Deliberately says nothing about the key itself, not even its length —
     * a log line is the easiest place in a system for a secret to end up. */
    ESP_LOGI(TAG, "new %s stored (%s)", slot->name,
             s_have_efuse ? "eFuse-wrapped" : "IN THE CLEAR");

    /* The key this one replaces, or the plaintext copy of a rewrapped one.
     * A failure is logged, but the new key is stored and that is what the
     * caller is asking about. */
    (void)clear_old_keys();
    return ESP_OK;
}

/* Remove one key. Not committed here: sc_key_erase() commits once, after
 * every slot is gone, so a reset cannot stop halfway with one key erased. */
static esp_err_t slot_erase(nvs_handle_t h, const slot_t *slot)
{
    const esp_err_t err = nvs_erase_key(h, slot->nvs_key);
    return (err == ESP_ERR_NVS_NOT_FOUND) ? ESP_OK : err;
}

sc_key_state_t sc_key_load(uint8_t scbk[SC_KEY_LEN])
{
    return slot_load(&SLOT_SC1, scbk);
}

esp_err_t sc_key_store(const uint8_t scbk[SC_KEY_LEN])
{
    return slot_store(&SLOT_SC1, scbk);
}

#if CONFIG_OPENREADER_SC2
sc_key_state_t sc_key_load_sc2(uint8_t scbk[SC2_KEY_LEN])
{
    return slot_load(&SLOT_SC2, scbk);
}

esp_err_t sc_key_store_sc2(const uint8_t scbk[SC2_KEY_LEN])
{
    return slot_store(&SLOT_SC2, scbk);
}
#endif

esp_err_t sc_key_erase(void)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_OK;   /* nothing stored; already in install mode */
    }
    if (err == ESP_OK) {
        err = slot_erase(h, &SLOT_SC1);
#if CONFIG_OPENREADER_SC2
        /* The paired key goes with the SC1 one. A reset that left a working
         * SC2 key behind would leave the reader trusting the old ACU over
         * SC2. */
        if (err == ESP_OK) {
            err = slot_erase(h, &SLOT_SC2);
        }
#endif
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
        /* Only after the commit: until then the entries are not erased. */
        if (err == ESP_OK) {
            err = clear_old_keys();
        }
    }
    if (err != ESP_OK) {
        /* The store won't open, or the keys won't come out of it. Rebuild
         * all of it, or the button could not recover the very state the log
         * says to use it for. Only keys are kept in NVS. */
        ESP_LOGW(TAG, "could not remove the keys one by one (%s); erasing "
                      "the whole store", esp_err_to_name(err));
        err = nvs_flash_erase();
        if (err == ESP_OK) {
            err = nvs_flash_init();
        }
    }

    if (err == ESP_OK) {
        ESP_LOGW(TAG, "SCBK erased — this reader is back in install mode "
                      "and will answer a handshake on SCBK-D");
#if CONFIG_OPENREADER_SC2
        ESP_LOGW(TAG, "SC2 SCBK erased — this reader will pair again");
#endif
    }
    return err;
}

sc_key_prot_t sc_key_protection(void)
{
    return s_have_efuse ? SC_KEY_PROT_EFUSE : SC_KEY_PROT_PLAIN;
}
