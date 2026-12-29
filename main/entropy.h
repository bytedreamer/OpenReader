/* The entropy source behind every random number this reader draws.
 *
 * esp_random() is a true random number generator only while the RF subsystem
 * is running, and this firmware never brings up Wi-Fi or Bluetooth. Without
 * another source it returns a repeatable sequence, and every nonce here
 * depends on it not doing that: a predictable PKOC or LEAF challenge makes a
 * captured card response replayable, and a predictable Secure Channel nonce
 * does the same for a captured handshake.
 */
#ifndef ENTROPY_H
#define ENTROPY_H

/* Turn on the SAR-ADC entropy source, which ESP-IDF provides for exactly this
 * case, and leave it on. Nothing in this firmware uses the ADC.
 *
 * Every module that draws random numbers calls this from its own init, so no
 * build configuration can leave it off. Only the first call does anything:
 * the ADC setup behind it is reference counted. Call from app_main's task
 * only. */
void entropy_enable(void);

#endif /* ENTROPY_H */
