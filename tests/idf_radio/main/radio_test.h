/* Shared between the two roles of the radio acceptance test. */
#ifndef RADIO_TEST_H
#define RADIO_TEST_H

#define RT_SSID "cedarphy-rt"
/* Channels every regulatory default allows, and that do not overlap. */
static const unsigned char rt_channels[] = {1, 6, 11};
#define RT_NCHAN (sizeof rt_channels / sizeof rt_channels[0])
#define RT_TX_DWELL_MS 5000                       /* transmitter stays this long on a channel */
#define RT_RX_DWELL_MS (RT_NCHAN * RT_TX_DWELL_MS + 1000) /* receiver: one full cycle and a bit */

#endif
