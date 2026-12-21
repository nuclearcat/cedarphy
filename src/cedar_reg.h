/*
 * Register map of the ESP32 radio, as far as a channel change uses it,
 * and the helpers every register access goes through.
 *
 * The radio's digital side is a set of memory-mapped blocks.  ESP-IDF
 * names some of their base addresses in soc/reg_base.h (DPORT, FE2, FE,
 * BT, NRX, BB) and documents no fields; the others have no public name.
 * Register and field names below are ours and say what the field
 * appears to do.  Addresses and bit positions are exact.  Most meanings
 * are inferred from how the fields are used and have not been confirmed
 * against the silicon; where a comment says "appears to", "most likely"
 * or "unverified", read it that way.  spec/glossary.md section 1 has
 * the full table.
 *
 * The analogue side (synthesiser, filters, PA) is not memory mapped; it
 * hangs off an internal I2C bus and is addressed by (block, host,
 * register), see the CEDAR_I2C_ names at the end.
 *
 * A field is given as an "msb, lsb" pair so that it can be handed
 * straight to cedar_reg_set_field() and cedar_reg_get_field().
 *
 * Written from the specifications in spec/.
 */
#ifndef CEDAR_REG_H
#define CEDAR_REG_H

#include <stdint.h>
#include "cedar_hal.h"
#include "cedar_place.h"

/* ------------------------------------------------------------------ */
/* Block base addresses                                                */
/* ------------------------------------------------------------------ */

#define CEDAR_BASE_DPORT  0x3ff00000u  /* DR_REG_DPORT_BASE: system glue */
#define CEDAR_BASE_FE2    0x3ff45000u  /* DR_REG_FE2_BASE: gain memory port,
                                          per-rate TX gain slots, TX timing */
#define CEDAR_BASE_FE     0x3ff46000u  /* DR_REG_FE_BASE: digital TX gain,
                                          TX/RX force */
#define CEDAR_BASE_SEQ    0x3ff4e000u  /* no public name: internal I2C
                                          masters, frequency memory and the
                                          channel-switch sequencer */
#define CEDAR_BASE_BT     0x3ff51000u  /* DR_REG_BT_BASE: Bluetooth baseband */
#define CEDAR_BASE_RXFE   0x3ff5c000u  /* no public name: receiver digital
                                          front end (AGC, noise floor, RSSI
                                          offsets, TX filter select) */
#define CEDAR_BASE_NRX    0x3ff5cc00u  /* DR_REG_NRX_BASE: OFDM receiver */
#define CEDAR_BASE_BB     0x3ff5d000u  /* DR_REG_BB_BASE: baseband top */
/* The Wi-Fi MAC block.  The peripheral space at 0x3ff40000 is also
 * visible at 0x60000000; the two MAC words the PHY touches are written
 * in the 0x6003xxxx form (0x60033c00 is the same register as
 * 0x3ff73c00). */
#define CEDAR_BASE_MAC    0x60033000u

/* ------------------------------------------------------------------ */
/* DPORT                                                               */
/* ------------------------------------------------------------------ */

/* DPORT_WIFI_BB_CFG_REG.  The public header names the register only. */
#define CEDAR_REG_WIFI_BB_CFG   (CEDAR_BASE_DPORT + 0x024u)
/* Most likely a level-sensitive reset of the baseband logic: state
 * machines and filter history are cleared, register contents survive. */
#define CEDAR_BB_CFG_RESET        0, 0
/* Most likely the baseband clocking mode: 0 for a 20 MHz channel, 1
 * for a 40 MHz channel (DAC, ADC and FFT at twice the rate). */
#define CEDAR_BB_CFG_CLOCK_MODE   3, 2
#define CEDAR_BB_CLOCK_20MHZ      0u
#define CEDAR_BB_CLOCK_40MHZ      1u

/* ------------------------------------------------------------------ */
/* FE2: gain memory port, per-rate gain slots, TX timing               */
/* ------------------------------------------------------------------ */

/* Gain memory write port.  The gain memory is the table from which the
 * hardware drives the analogue blocks' control lines: one 64-bit entry
 * per gain setting, written as two 32-bit halves through DATA under
 * control of CTRL.  The field roles are inferred from the write
 * sequence: */
#define CEDAR_REG_GAIN_MEM_CTRL (CEDAR_BASE_FE2 + 0x034u)
#define CEDAR_GAIN_MEM_CMD        17, 0   /* everything below, at once */
#define CEDAR_GAIN_MEM_STROBES    17, 16  /* bit 16 appears to be the write
                                             strobe; bit 17 is only ever
                                             cleared, purpose unknown */
#define CEDAR_GAIN_MEM_ADDR_SHIFT 8       /* [15:8] entry address 0..255 */
/* [7:0] appear to be byte-lane write enables: 0xf0 stores the half
 * that takes the second word, 0x0f the half that takes the first.
 * These are the lane mask plus the bit 16 strobe: */
#define CEDAR_GAIN_MEM_WRITE_B    0x100f0u
#define CEDAR_GAIN_MEM_WRITE_A    0x1000fu
#define CEDAR_REG_GAIN_MEM_DATA (CEDAR_BASE_FE2 + 0x038u)

/* Sixteen registers of eight 4-bit fields: most likely one 128-entry
 * table indexed by the hardware's 7-bit TX rate code, giving the gain
 * slot (0..7) a frame of that rate uses.  Four registers per group: */
#define CEDAR_REG_RATE_SLOT_11B(q) (CEDAR_BASE_FE2 + 0x03cu + 4u * (q))
#define CEDAR_REG_RATE_SLOT_11G(q) (CEDAR_BASE_FE2 + 0x04cu + 4u * (q))
#define CEDAR_REG_RATE_SLOT_HT(q)  (CEDAR_BASE_FE2 + 0x05cu + 4u * (q))
#define CEDAR_REG_RATE_SLOT_SGI(q) (CEDAR_BASE_FE2 + 0x06cu + 4u * (q))
#define CEDAR_RATE_SLOT_UPPER_HALF 31, 16  /* fields 4..7: the odd rate */
#define CEDAR_RATE_SLOT_LOWER_HALF 15, 0   /* fields 0..3: the even rate */

/* Bit 30 appears to say "front-end TX delay bypassed": the public
 * phy_get_fetx_delay() returns 0 when it is set and 40 otherwise. */
#define CEDAR_REG_FETX_STATUS   (CEDAR_BASE_FE2 + 0x0d0u)
#define CEDAR_FETX_DELAY_BYPASSED (1u << 30)

/* A TX timing delay, most likely in sample-clock ticks.  Which event
 * it times is unverified. */
#define CEDAR_REG_TX_DELAY_B    (CEDAR_BASE_FE2 + 0x0f0u)
#define CEDAR_TX_DELAY_B_TICKS    8, 0

/* Antenna switch patterns.  A row of 4-bit fields, one every 8 bits,
 * runs from bit 8 of the first register to bit 0 of the fourth.  Each
 * field appears to be the pattern driven on the external
 * antenna-switch lines in one situation, two fields per situation
 * (what distinguishes the two is not known): */
#define CEDAR_REG_ANT_PATTERN(n) (CEDAR_BASE_FE2 + 0x104u + 4u * (n))
#define CEDAR_ANT0_WIFI_TX_A      11, 8
#define CEDAR_ANT0_WIFI_TX_B      19, 16
#define CEDAR_ANT0_WIFI_RX0_A     27, 24
#define CEDAR_ANT1_WIFI_RX0_B     3, 0
#define CEDAR_ANT1_WIFI_RX1_A     11, 8
#define CEDAR_ANT1_WIFI_RX1_B     19, 16
#define CEDAR_ANT1_BT_TX_A        27, 24
#define CEDAR_ANT2_BT_TX_B        3, 0
#define CEDAR_ANT2_BT_RX0_A       11, 8
#define CEDAR_ANT2_BT_RX0_B       19, 16
#define CEDAR_ANT2_BT_RX1_A       27, 24
#define CEDAR_ANT3_BT_RX1_B       3, 0

/* ------------------------------------------------------------------ */
/* Initialisation: resets, supplies, internal I2C masters, parallel bus */
/* ------------------------------------------------------------------ */

/* Bit 1 of DPORT_WIFI_BB_CFG_REG appears to be the baseband's enable:
 * closing the radio clears it. */
#define CEDAR_BB_CFG_ENABLE       1, 1
/* DPORT_CORE_RST_EN_REG: bit 0 DPORT_WIFIBB_RST (per the public header
 * name; the spec reads it as the baseband reset), bit 1 DPORT_FE_RST,
 * the RF front end's digital part. */
#define CEDAR_REG_CORE_RST      (CEDAR_BASE_DPORT + 0x0d0u)
#define CEDAR_CORE_RST_BB_FE      1, 0
/* RTC_CNTL_ANA_CONF_REG.  Bits 31, 30, 28 and 27 (PLL_I2C_PU,
 * CKGEN_I2C_PU, RFRX_PBUS_PU, TXRF_I2C_PU) power the internal I2C and
 * parallel bus interfaces of the analogue blocks; bit 29 has no
 * public name and is switched on with them but never off. */
#define CEDAR_REG_RTC_ANA_CONF  0x3ff48030u
#define CEDAR_RTC_ANA_IF_POWER_ON  0xf8000000u
#define CEDAR_RTC_ANA_IF_POWER_OFF_MASK 0x27ffffffu
/* APB_CTRL_SYSCLK_CONF_REG, APB_CTRL_CLK_320M_EN: the fast clock the
 * baseband converters most likely need. */
#define CEDAR_REG_APB_SYSCLK_CONF 0x3ff66000u
#define CEDAR_APB_CLK_320M_EN     10, 10

/* Command word of internal I2C master h (0..4).  One store performs a
 * whole register access: [7:0] block, [15:8] register, [23:16] data,
 * bit 24 write, bit 25 busy. */
#define CEDAR_REG_I2C_MASTER(h) (CEDAR_BASE_SEQ + 4u * (h))
#define CEDAR_I2C_CMD_WRITE       (1u << 24)
#define CEDAR_I2C_CMD_BUSY        (1u << 25)
#define CEDAR_I2C_CMD_DATA        23, 16
/* ANA_CONFIG_REG: [17:8] gate the I2C slave of one analogue block
 * each, active low. */
#define CEDAR_REG_ANA_CONFIG    (CEDAR_BASE_SEQ + 0x044u)

/* More fields of the sequencer control word. */
#define CEDAR_SEQ_STEP_COUNT      14, 10
#define CEDAR_SEQ_BIT24           24, 24  /* these three: our best guess */
#define CEDAR_SEQ_BIT29           29, 29  /* is enables of the */
#define CEDAR_SEQ_BIT30           30, 30  /* sequencer's I2C path */
/* Sequencer configuration: which I2C writes make up a channel switch.
 * Per step: a host (4 bits), a target (register << 8 | block) and a
 * data source (5 bits: low nibble and top bit kept apart).  The
 * sources exist twice, in two identical sets. */
#define CEDAR_REG_SEQ_CONST(n)  (CEDAR_BASE_SEQ + ((n) < 2u ? 0x0c8u + 4u * (n) : 0x114u + 4u * ((n) - 2u)))
#define CEDAR_REG_SEQ_SRC_LOW_A(n) (CEDAR_BASE_SEQ + 0x0d0u + 4u * (n))
#define CEDAR_REG_SEQ_TARGET(n) (CEDAR_BASE_SEQ + ((n) < 8u ? 0x0d8u + 4u * (n) : 0x10cu + 4u * ((n) - 8u)))
#define CEDAR_REG_SEQ_HOST(n)   (CEDAR_BASE_SEQ + 0x100u + 4u * (n))
#define CEDAR_REG_SEQ_SRC_LOW_B(n) (CEDAR_BASE_SEQ + 0x11cu + 4u * (n))
#define CEDAR_REG_SEQ_SRC_BOTH  (CEDAR_BASE_SEQ + 0x124u)
#define CEDAR_REG_SEQ_SRC_TOP_A (CEDAR_BASE_SEQ + 0x128u)
#define CEDAR_REG_SEQ_SRC_TOP_B (CEDAR_BASE_SEQ + 0x12cu)
#define CEDAR_REG_SEQ_STEP_FLAGS (CEDAR_BASE_SEQ + 0x164u)

/* Parallel bus: 9-bit control words from the digital part to the
 * analogue blocks, addressed by bus 0..5 and word 1 or 2.  Normally
 * they come from the gain memory; in forced mode software sets them
 * one at a time here. */
#define CEDAR_REG_PBUS_FORCE    (CEDAR_BASE_FE + 0x094u)
#define CEDAR_PBUS_FORCE_MODE     0, 0
#define CEDAR_PBUS_FORCE_STROBE   1, 1
#define CEDAR_REG_FE_9C         (CEDAR_BASE_FE + 0x09cu)
#define CEDAR_FE_9C_BIT14         14, 14
#define CEDAR_FE_9C_BIT27         27, 27  /* only ever cleared */
/* The lists of parallel bus words the hardware plays by itself: two
 * 16-bit descriptors per register (last address << 8 | first). */
#define CEDAR_REG_PBUS_LIST(k)  (CEDAR_BASE_FE + 0x030u + 4u * (k))
#define CEDAR_REG_FE_4C         (CEDAR_BASE_FE + 0x04cu)
#define CEDAR_FE_4C_VALUE         15, 8
#define CEDAR_REG_FE_B8         (CEDAR_BASE_FE + 0x0b8u)
#define CEDAR_FE_B8_BIT29         29, 29
/* More fields of the TX/RX force register: three two-bit force
 * fields (2 appears to mean "forced off"), the sample clock gates and
 * the busy flag of the parallel bus force strobe. */
#define CEDAR_TXRX_FORCE_RX       9, 8
#define CEDAR_TXRX_FORCE_TX       11, 10
#define CEDAR_TXRX_FORCE_THIRD    13, 12
#define CEDAR_TXRX_RX_CLK_EN      15, 14
#define CEDAR_TXRX_TX_CLK_EN      17, 16
#define CEDAR_TXRX_BIT24          24, 24
#define CEDAR_TXRX_PBUS_BUSY      31, 31
/* Three single enables in the gain memory block, purpose unknown.
 * The second register also carries the TX I/Q correction that acts
 * while bit 12 is clear: a signed gain and a signed phase correction.
 * With bit 12 set the correction most likely comes from the gain
 * memory entry in use; bit 11 is only ever set, perhaps the enable of
 * the correction as such. */
#define CEDAR_REG_FE2_D8        (CEDAR_BASE_FE2 + 0x0d8u)
#define CEDAR_REG_FE2_DC        (CEDAR_BASE_FE2 + 0x0dcu)
#define CEDAR_TXIQ_GAIN_CORR      4, 0
#define CEDAR_TXIQ_PHASE_CORR     10, 5
#define CEDAR_TXIQ_ENABLE         11, 11
#define CEDAR_TXIQ_FROM_GAIN_MEM  12, 12
/* The RX I/Q correction lives in the same register in the same
 * format: a 5-bit signed gain term and a 6-bit signed phase term,
 * both in 1/256 (0.034 dB, 0.22 degrees).  ROM code loads the two
 * fields.  Bit 28 most likely takes the correction from the gain
 * memory entry in use instead (each RX entry carries an 11-bit word);
 * bit 27 most likely enables the correction as such: the RX DC
 * calibration clears it for its measurements, the RX I/Q calibration
 * sets it. */
#define CEDAR_RXIQ_GAIN_CORR      20, 16
#define CEDAR_RXIQ_PHASE_CORR     26, 21
#define CEDAR_RXIQ_ENABLE         27, 27
#define CEDAR_RXIQ_FROM_GAIN_MEM  28, 28
#define CEDAR_REG_FE2_114       (CEDAR_BASE_FE2 + 0x114u)
/* Forced RX gain table index and its enable. */
#define CEDAR_RX_FORCE_GAIN_INDEX 31, 24
#define CEDAR_RX_FORCE_GAIN_EN    23, 23
/* A MAC register; [31:16] is our best guess a time the MAC allows for
 * a hardware-triggered channel switch. */
#define CEDAR_REG_MAC_D38       (CEDAR_BASE_MAC + 0xd38u)

/* ------------------------------------------------------------------ */
/* TX power detector and the SAR ADC that reads it                     */
/* ------------------------------------------------------------------ */

/* The detector's control and results sit in the sequencer block.
 * Status, as far as it is understood: bit 0 "detector runs
 * continuously"; [26:24] state of its measurement state machine, 0 =
 * idle; bit 31 most likely "a triggered single measurement has not
 * completed yet". */
#define CEDAR_REG_PWDET_STATUS  (CEDAR_BASE_SEQ + 0x050u)
#define CEDAR_PWDET_CONTINUOUS    0, 0
#define CEDAR_PWDET_START         1, 1    /* 0 then 1 starts one
                                            conversion */
#define CEDAR_PWDET_STATE         26, 24
#define CEDAR_PWDET_PENDING       31, 31
/* Bit 0: a 0-to-1 edge appears to request one measurement during a
 * coming transmission.  [31:24]: bit 31 of unknown meaning, then the
 * hardware rate code (rate * 4 + sub) of the frame that was sampled. */
#define CEDAR_REG_PWDET_MEAS    (CEDAR_BASE_SEQ + 0x060u)
#define CEDAR_PWDET_MEAS_TRIGGER  0, 0
#define CEDAR_PWDET_MEAS_RATE     31, 24
/* The eight 12-bit conversions of one measurement, stored inverted. */
#define CEDAR_REG_PWDET_SAMPLE(i) (CEDAR_BASE_SEQ + 0x080u + 4u * (i))
#define CEDAR_PWDET_SAMPLE_MASK   0xfffu

/* The ADC itself belongs to the low-power sensor block.  Registers
 * and fields carry the names of the public ESP-IDF headers. */
#define CEDAR_BASE_SENS   0x3ff48800u  /* DR_REG_SENS_BASE */
#define CEDAR_BASE_APB_CTRL 0x3ff66000u /* DR_REG_APB_CTRL_BASE */

#define CEDAR_REG_SENS_SAR_START_FORCE (CEDAR_BASE_SENS + 0x02cu)
#define CEDAR_SENS_SAR2_BIT_WIDTH   3, 2   /* 3 = 12 bits */
#define CEDAR_SENS_SAR2_PWDET_CCT   7, 5   /* detector sampling
                                              capacitor setting */
#define CEDAR_REG_SENS_SAR_ATTEN2   (CEDAR_BASE_SENS + 0x038u)
#define CEDAR_SENS_SAR2_ATTEN_FIRST 1, 0   /* attenuation fields 0 */
#define CEDAR_SENS_SAR2_ATTEN_LAST  31, 30 /* and 15; 0 = 0 dB */
#define CEDAR_REG_SENS_SAR_SLAVE_ADDR3 (CEDAR_BASE_SENS + 0x044u)
#define CEDAR_SENS_TSENS_OUT        29, 22
#define CEDAR_REG_SENS_SAR_TSENS_CTRL (CEDAR_BASE_SENS + 0x04cu)
#define CEDAR_SENS_TSENS_POWER_UP   24, 24
#define CEDAR_SENS_TSENS_DUMP_OUT   26, 26
#define CEDAR_REG_SENS_SAR_READ_CTRL2 (CEDAR_BASE_SENS + 0x090u)
#define CEDAR_SENS_SAR2_PWDET_FORCE 27, 27 /* detector controller owns
                                              ADC2 */
#define CEDAR_SENS_SAR2_DIG_FORCE   28, 28 /* digital controller does */
#define CEDAR_REG_SENS_SAR_MEAS_START2 (CEDAR_BASE_SENS + 0x094u)
#define CEDAR_SENS_SAR2_EN_PAD      30, 19 /* pads connected to ADC2 */
#define CEDAR_SENS_SAR2_EN_PAD_FORCE 31, 31
#define CEDAR_REG_APB_SARADC_CTRL   (CEDAR_BASE_APB_CTRL + 0x010u)
#define CEDAR_APB_SARADC_SAR2_MUX   2, 2   /* 0: ADC2 to the detector
                                              controller */

/* ------------------------------------------------------------------ */
/* FE: digital TX gain, TX/RX force                                    */
/* ------------------------------------------------------------------ */

/* [25:18]: where in the gain memory the TX entries start. */
#define CEDAR_REG_TX_GAIN_BASE  (CEDAR_BASE_FE + 0x000u)
#define CEDAR_TX_GAIN_BASE_ADDR   25, 18
/* Digital TX gain of the eight gain slots, one signed byte each in
 * 0.25 dB, slot 0 (resp. 4) in the low byte. */
#define CEDAR_REG_TX_DGAIN_0_3  (CEDAR_BASE_FE + 0x004u)
#define CEDAR_REG_TX_DGAIN_4_7  (CEDAR_BASE_FE + 0x008u)
/* [11:8] appear to be two "force off" pairs that park the transmitter
 * and the receiver.  Which bit does what is unverified. */
#define CEDAR_REG_TXRX_FORCE    (CEDAR_BASE_FE + 0x0a0u)
#define CEDAR_TXRX_FORCE_OFF      11, 8
/* The two bits of the RX sample clock gate, which ROM-table entry 16
 * writes together.  The RX DC calibration sets them one at a time;
 * one may be the ADC clock and the other the clock of the digital
 * receive chain. */
#define CEDAR_TXRX_RX_CLK_FIRST   14, 14
#define CEDAR_TXRX_RX_CLK_SECOND  15, 15

/* The baseband estimator: a block of the digital front end that sums
 * the receiver's I and Q samples, and their power, over a programmed
 * number of samples.  Bit 0 of the control word enables the block,
 * bit 1 starts one accumulation, bit 31 reports that it is complete.
 * [20:19] there and [27:26] of the mode register are always written 2
 * and 1; they probably select where in the receive chain the samples
 * are taken and what the block computes.  The sums of I and Q carry
 * six fractional bits; the power sum is in units eight times coarser
 * than I squared. */
#define CEDAR_REG_EST_MODE      (CEDAR_BASE_FE + 0x060u)
#define CEDAR_EST_MODE_SEL        27, 26
#define CEDAR_REG_EST_CTRL      (CEDAR_BASE_FE + 0x07cu)
#define CEDAR_EST_ENABLE          0, 0
#define CEDAR_EST_START           1, 1
#define CEDAR_EST_LENGTH          16, 2
#define CEDAR_EST_TAP             20, 19
#define CEDAR_EST_DONE            (1u << 31)
#define CEDAR_REG_EST_SUM_I     (CEDAR_BASE_FE + 0x0dcu)
#define CEDAR_REG_EST_SUM_Q     (CEDAR_BASE_FE + 0x0e0u)
#define CEDAR_REG_EST_SUM_POWER (CEDAR_BASE_FE + 0x0e4u)

/* ------------------------------------------------------------------ */
/* Frequency memory and channel-switch sequencer                       */
/* ------------------------------------------------------------------ */

/* Frequency memory data at the selected address. */
#define CEDAR_REG_FREQ_MEM_RDATA (CEDAR_BASE_SEQ + 0x0c0u)
#define CEDAR_REG_FREQ_MEM_WDATA (CEDAR_BASE_SEQ + 0x148u)

/* Sequencer control word.  The sequencer replays a fixed list of
 * internal I2C writes that retunes the radio. */
#define CEDAR_REG_SEQ_CTRL      (CEDAR_BASE_SEQ + 0x0c4u)
/* [7:0] has two uses: the frequency memory address (word 0..254), and
 * the channel command, which is twice the channel code. */
#define CEDAR_SEQ_ADDR            7, 0
#define CEDAR_SEQ_START           8, 8    /* run the sequence once */
#define CEDAR_SEQ_MEM_STROBE      9, 9    /* frequency memory write strobe */
/* Two 4-bit fields, our best guess sequencer timing (settle or
 * inter-step delays) for baseband-triggered switches; unverified. */
#define CEDAR_SEQ_TIMING_A        19, 16
#define CEDAR_SEQ_TIMING_B        23, 20
#define CEDAR_SEQ_HW_INHIBIT      25, 25  /* baseband may not trigger */
/* Where each step takes its data byte from. */
#define CEDAR_SEQ_MODE            28, 27
#define CEDAR_SEQ_MODE_MEMORY     0u      /* straight from the frequency
                                             memory record (normal) */
#define CEDAR_SEQ_MODE_WIFI       2u      /* from the channel data
                                             registers */
#define CEDAR_SEQ_DONE            31, 31  /* sequence finished */

/* Channel data registers: byte i is what step i of the sequence writes
 * in Wi-Fi mode.  Twenty bytes, little-endian, four per register. */
#define CEDAR_REG_CHAN_DATA(n)  (CEDAR_BASE_SEQ + 0x130u + 4u * (n))
/* Byte 1 is the step that writes the VCO tuning-capacitor code. */
#define CEDAR_CHAN_DATA0_VCO_CAP  15, 8

/* Bit 31: a hardware-triggered switch is in progress. */
#define CEDAR_REG_SEQ_STATUS    (CEDAR_BASE_SEQ + 0x168u)
#define CEDAR_SEQ_BUSY            31, 31

/* ------------------------------------------------------------------ */
/* Bluetooth baseband                                                  */
/* ------------------------------------------------------------------ */

/* Appears to be a Bluetooth inter-frame-space timing value that
 * compensates the front-end TX delay; its unit is unknown. */
#define CEDAR_REG_BT_IFS        (CEDAR_BASE_BT + 0x03cu)
#define CEDAR_BT_IFS_TIMING       20, 11

/* Bit 0: our best guess is "Bluetooth may request frequency changes";
 * it is cleared while the radio is held on the Wi-Fi channel. */
#define CEDAR_REG_BT_HOP        (CEDAR_BASE_BT + 0x040u)
#define CEDAR_BT_HOP_ALLOWED      0, 0

/* ------------------------------------------------------------------ */
/* Receiver digital front end                                          */
/* ------------------------------------------------------------------ */

/* Noise floor the receiver assumes: signed 10 bits in 0.25 dBm.  Bit 4
 * most likely selects this software value over the hardware's own
 * running estimate. */
#define CEDAR_REG_NOISE_FLOOR   (CEDAR_BASE_RXFE + 0x018u)
#define CEDAR_NOISE_FLOOR_VALUE   14, 5
#define CEDAR_NOISE_FLOOR_USE_SW  4, 4
/* Pulsed to restart the hardware's noise estimator (the exact role is
 * unverified). */
#define CEDAR_NOISE_FLOOR_RESTART 27, 27
/* The hardware's own noise estimate, same format as the value above. */
#define CEDAR_REG_NOISE_MEASURED (CEDAR_BASE_RXFE + 0x050u)
#define CEDAR_NOISE_MEASURED_VALUE 9, 0

/* Receiver sensitivity thresholds.  Which detector each one belongs to
 * is not known; they are named after their units.  The first group is
 * relative to the noise floor in 0.5 dB steps (two 9-bit and two
 * 8-bit fields, plus the detection threshold in AGC_DETECT); the
 * second holds three absolute levels in 0.25 dBm, 10 bits each. */
#define CEDAR_REG_SENSE_REL_A   (CEDAR_BASE_RXFE + 0x010u)
#define CEDAR_REG_SENSE_REL_B   (CEDAR_BASE_RXFE + 0x014u)
#define CEDAR_SENSE_REL_9BIT      31, 23
#define CEDAR_REG_SENSE_REL_C   (CEDAR_BASE_RXFE + 0x044u)
#define CEDAR_SENSE_REL_C_VALUE   7, 0
#define CEDAR_REG_SENSE_REL_D   (CEDAR_BASE_RXFE + 0x124u)
#define CEDAR_SENSE_REL_D_VALUE   23, 16
#define CEDAR_REG_SENSE_ABS     (CEDAR_BASE_RXFE + 0x0ccu)
#define CEDAR_SENSE_ABS_A         9, 0
#define CEDAR_SENSE_ABS_B         19, 10
#define CEDAR_SENSE_ABS_C         29, 20

/* [23:16] appears to be a detection threshold, our best guess dB above
 * the noise floor needed to start packet detection. */
#define CEDAR_REG_AGC_DETECT    (CEDAR_BASE_RXFE + 0x01cu)
#define CEDAR_AGC_DETECT_THRESHOLD 23, 16
/* AGC run mode: 1 running, 0 stopped (most likely). */
#define CEDAR_REG_AGC_MODE      (CEDAR_BASE_RXFE + 0x030u)
#define CEDAR_AGC_MODE_RUN        5, 4
#define CEDAR_AGC_MODE_RX_HOLD    8, 8    /* see cedar_rom0_phy_disable_agc */
/* Bit 26 is set on both the disable and the enable path and never
 * cleared by software.  Our best guess is a restart or "reload" request
 * that the hardware clears itself; unverified. */
#define CEDAR_REG_AGC_RESTART   (CEDAR_BASE_RXFE + 0x038u)
#define CEDAR_AGC_RESTART_REQ     26, 26
/* A signed level in the same bit position as the detection threshold.
 * Purpose unknown; see cedar_hw_freq_switch_on(). */
#define CEDAR_REG_AGC_LEVEL     (CEDAR_BASE_RXFE + 0x07cu)
#define CEDAR_AGC_LEVEL_VALUE     23, 16
/* Bit 0 appears to hold the AGC, parking the receiver. */
#define CEDAR_REG_AGC_HOLD      (CEDAR_BASE_RXFE + 0x080u)
#define CEDAR_AGC_HOLD_BIT        0, 0
/* [7:6] appear to force the Wi-Fi receiver idle: 3 keeps it shut while
 * only Bluetooth uses the radio, 0 lets it receive. */
#define CEDAR_AGC_WIFI_RX_IDLE    7, 6

/* Antenna selection control.  Bits 1 and 3 appear to enable automatic
 * RX antenna selection for Wi-Fi and for Bluetooth; bit 11 picks the
 * default antenna when selection is not automatic. */
#define CEDAR_REG_ANT_CTRL      (CEDAR_BASE_RXFE + 0x11cu)
#define CEDAR_ANT_CTRL_WIFI_AUTO  1, 1
#define CEDAR_ANT_CTRL_BT_AUTO    3, 3
#define CEDAR_ANT_CTRL_DEFAULT    11, 11

/* Three bits that are cleared to turn the vendor's long-range mode
 * off; most likely the receiver's enables for long-range detection
 * and decoding. */
#define CEDAR_REG_LR_A          (CEDAR_BASE_RXFE + 0x860u)
#define CEDAR_LR_A_BIT10          10, 10
#define CEDAR_LR_A_BIT11          11, 11
#define CEDAR_REG_LR_B          (CEDAR_BASE_RXFE + 0x87cu)
#define CEDAR_LR_B_BIT11          11, 11

/* RX gain (RSSI) offsets, one signed byte each, for what appear to be
 * three receivers: OFDM, 802.11b (unverified) and Bluetooth. */
#define CEDAR_REG_RX_OFFSET_OFDM (CEDAR_BASE_RXFE + 0x02cu)
#define CEDAR_RX_OFFSET_OFDM_VALUE 7, 0
#define CEDAR_REG_RX_OFFSET_11B (CEDAR_BASE_RXFE + 0x0a0u)
#define CEDAR_RX_OFFSET_11B_VALUE 31, 24
#define CEDAR_REG_RX_OFFSET_BT  (CEDAR_BASE_RXFE + 0x0d0u)
#define CEDAR_RX_OFFSET_BT_VALUE  16, 9

/* Most likely the digital TX pulse-shaping filter select. */
#define CEDAR_REG_TX_FILTER     (CEDAR_BASE_RXFE + 0x400u)
#define CEDAR_TX_FILTER_SELECT    14, 13
#define CEDAR_TX_FILTER_NORMAL    3u
#define CEDAR_TX_FILTER_CH14      1u      /* narrower, for channel 14 */

/* 0 in 20 MHz, 3 in any 40 MHz configuration; our best guess is one
 * enable per 20 MHz half. */
#define CEDAR_REG_RX_HALVES     (CEDAR_BASE_RXFE + 0x450u)
#define CEDAR_RX_HALVES_ENABLE    3, 2
#define CEDAR_RX_HALVES_20MHZ     0u
#define CEDAR_RX_HALVES_40MHZ     3u

/* ------------------------------------------------------------------ */
/* OFDM receiver (NRX)                                                 */
/* ------------------------------------------------------------------ */

/* Bit 0: the primary 20 MHz channel is the upper half of the 40 MHz
 * channel (set when the secondary is below). */
#define CEDAR_REG_NRX_PRIMARY   (CEDAR_BASE_NRX + 0x00cu)
#define CEDAR_NRX_PRIMARY_UPPER   0, 0
/* Channel estimate capture (CSI).  Two "off" bits of the same
 * register: most likely the smoothing of the estimate over adjacent
 * subcarriers, in two parts.  The two 3-bit fields that are cleared
 * with the smoothing off may be its coefficients or its length. */
#define CEDAR_NRX_CSI_SMOOTH_OFF_A 21, 21
#define CEDAR_NRX_CSI_SMOOTH_OFF_B 22, 22
#define CEDAR_REG_NRX_CSI_FILT_A (CEDAR_BASE_NRX + 0x104u)
#define CEDAR_REG_NRX_CSI_FILT_B (CEDAR_BASE_NRX + 0x108u)
#define CEDAR_NRX_CSI_FILT_FIELD   2, 0
/* What is captured: the long training field of a legacy frame, that
 * of an HT frame, the second one of an STBC frame; and a forced
 * scaling shift in place of the automatic one.  The names follow the
 * fields of ESP-IDF's wifi_csi_config_t. */
#define CEDAR_REG_NRX_CSI_DUMP  (CEDAR_BASE_NRX + 0x10cu)
#define CEDAR_NRX_CSI_HTLTF       0, 0
#define CEDAR_NRX_CSI_LLTF        1, 1
#define CEDAR_NRX_CSI_STBC_HTLTF2 2, 2
#define CEDAR_NRX_CSI_SHIFT_FORCE 3, 3
#define CEDAR_NRX_CSI_SHIFT       7, 4
/* An "off" bit: most likely the averaging of the legacy and HT
 * training field estimates. */
#define CEDAR_REG_RXFE_074      (CEDAR_BASE_RXFE + 0x074u)
#define CEDAR_RXFE_LTF_MERGE_OFF  13, 13

/* Ratio of the 80 MHz sample clock to the carrier frequency, in fixed
 * point with FRAC_BITS fraction bits; see cedar_spur.c. */
#define CEDAR_REG_NRX_CLOCK_RATIO (CEDAR_BASE_NRX + 0x048u)
#define CEDAR_NRX_CLOCK_RATIO_VALUE 23, 0
#define CEDAR_NRX_CLOCK_RATIO_FRAC_BITS 28, 24

/* ------------------------------------------------------------------ */
/* Baseband top (BB)                                                   */
/* ------------------------------------------------------------------ */

#define CEDAR_REG_BB_TOP        (CEDAR_BASE_BB + 0x000u)
/* Receiver: 20 MHz signal centred inside the 40 MHz digital path (the
 * bit the ROM's rom_bb_rx_ht20_cen_bcov_en writes). */
#define CEDAR_BB_TOP_RX_HT20_CENTRED 6, 6
/* A TX timing value of the same family as the two TX delays. */
#define CEDAR_BB_TOP_TX_TIMING    28, 23

/* Bit 29 appears to say that the Bluetooth baseband currently drives
 * channel selection.  Always 0 in a Wi-Fi-only image. */
#define CEDAR_REG_BB_OWNER      (CEDAR_BASE_BB + 0x008u)
#define CEDAR_BB_OWNER_BT         29, 29

/* Spur notch slots: [12:0] the spur frequency as a signed fraction of
 * the 40 MHz sample rate, bit 13 the enable.  Slot 0 has the same
 * layout and is never used; slots 1..3 belong to the three board
 * descriptors. */
#define CEDAR_REG_NOTCH(k)      (CEDAR_BASE_BB + 0x014u + 4u * (k))
#define CEDAR_NOTCH_ENABLE        13, 13

/* A TX timing delay, most likely in sample-clock ticks. */
#define CEDAR_REG_TX_DELAY_A    (CEDAR_BASE_BB + 0x030u)
#define CEDAR_TX_DELAY_A_TICKS    9, 0

/* Baseband watchdog on the receive state machine.  In the interrupt
 * register bit 30 appears to enable the interrupt and writing 1 to bit
 * 29 to acknowledge a pending one (it is never written back to 0, so
 * it is presumably write-one-to-clear or self-clearing).  Bit 31 there
 * and bit 30 of the other register most likely let the watchdog reset
 * the baseband by itself. */
#define CEDAR_REG_BB_WDT_RESET  (CEDAR_BASE_BB + 0x03cu)
#define CEDAR_BB_WDT_RESET_EN_A   30, 30
#define CEDAR_REG_BB_WDT_INT    (CEDAR_BASE_BB + 0x040u)
#define CEDAR_BB_WDT_INT_ACK      29, 29
#define CEDAR_BB_WDT_INT_ENABLE   30, 30
#define CEDAR_BB_WDT_RESET_EN_B   31, 31

/* Hardware noise measurement: bit 0 of the first appears to gate it,
 * bit 0 of the second to re-arm it.  The roles are our best guess;
 * the order of use is what is established. */
#define CEDAR_REG_NOISE_GATE    (CEDAR_BASE_BB + 0x044u)
#define CEDAR_NOISE_GATE_OPEN     0, 0
#define CEDAR_REG_NOISE_ARM     (CEDAR_BASE_BB + 0x050u)
#define CEDAR_NOISE_ARM_BIT       0, 0

/* ------------------------------------------------------------------ */
/* MAC block                                                           */
/* ------------------------------------------------------------------ */

/* Most likely a free-running microsecond counter. */
#define CEDAR_REG_MAC_USEC_TIMER (CEDAR_BASE_MAC + 0xc00u)
/* Bit 27 appears to be the MAC/transmit side of "20 MHz frame centred
 * in a 40 MHz clocked baseband". */
#define CEDAR_REG_MAC_BW        (CEDAR_BASE_MAC + 0xc6cu)
#define CEDAR_MAC_BW_TX_HT20_CENTRED 27, 27

/* ---- Initialisation, baseband side (spec/init_baseband.md,
 * spec/init_entry.md).  Most of what the register init writes has no
 * known meaning; those registers are named by address in
 * cedar_init_regs.c and only the ones used elsewhere get a name here. */

#define CEDAR_REG_BT_DGAIN_0_3  (CEDAR_BASE_FE + 0x00cu)  /* Bluetooth
                                   counterparts of TX_DGAIN: one signed
                                   byte per power level, 0.25 dB */
#define CEDAR_REG_BT_DGAIN_4_7  (CEDAR_BASE_FE + 0x010u)
#define CEDAR_RX_GAIN_MAX_WIFI    14, 8   /* in RX_OFFSET_OFDM: last index
                                             of the Wi-Fi RX gain table */
#define CEDAR_REG_RX_GAIN_BT    (CEDAR_BASE_RXFE + 0x0a4u)
#define CEDAR_RX_GAIN_MAX_BT      21, 15  /* the same for Bluetooth */
#define CEDAR_SENS_TSENS_CLK_DIV    23, 16
#define CEDAR_SENS_TSENS_POWER_UP_FORCE 25, 25
#define CEDAR_TX_FILTER_OFFSET_MODE 18, 16 /* cleared with a frequency
                                             offset; meaning not known */
#define CEDAR_REG_SEQ_TX_LEAD   (CEDAR_BASE_SEQ + 0x054u)
#define CEDAR_SEQ_TX_LEAD_VALUE   7, 0    /* 100 normally, 200 with a
                                             frequency offset; our best
                                             guess is a settling time */
/* MAC: transmit protection.  Setting [26:15] appears to stop the MAC
 * from starting transmissions; bits 14:13 read back non-zero while
 * one is still going on.  Reached at this address, not at its alias. */
#define CEDAR_REG_MAC_PROTECT   (CEDAR_BASE_MAC + 0xcb8u)
#define CEDAR_MAC_PROTECT_FIRST   0x00008000u
#define CEDAR_MAC_PROTECT_ALL     0x07ff8000u
#define CEDAR_MAC_PROTECT_BUSY    0x00006000u

/* ------------------------------------------------------------------ */
/* Internal I2C: analogue blocks                                       */
/* ------------------------------------------------------------------ */

/* "Block" is the device address of one analogue macro, "host" the
 * internal bus master that reaches it.  The roles are inferred from
 * what is written to them. */
#define CEDAR_I2C_SYNTH        0x62u  /* RF synthesiser: VCO, its
                                         calibration and tracking */
#define CEDAR_I2C_SYNTH_HOST   1u
#define CEDAR_I2C_BBFILT       0x67u  /* baseband analogue: TX and RX
                                         channel filters */
#define CEDAR_I2C_BBFILT_HOST  1u
#define CEDAR_I2C_TXRF         0x6bu  /* RF transmitter: PA driver and PA */
#define CEDAR_I2C_TXRF_HOST    2u
#define CEDAR_I2C_DIVIDER      0x63u  /* synthesiser divider */
#define CEDAR_I2C_DIVIDER_HOST 0u
#define CEDAR_I2C_RXRF         0x64u  /* receive capacitor codes live here */
#define CEDAR_I2C_RXRF_HOST    0u
#define CEDAR_I2C_BBPLL        0x66u  /* I2C_BBPLL: system PLL, ADC/DAC
                                         clock dividers and delays */
#define CEDAR_I2C_BBPLL_HOST   4u
#define CEDAR_I2C_ADC          0x68u  /* our best guess: ADC/DAC block */
#define CEDAR_I2C_ADC_HOST     3u
#define CEDAR_I2C_BIAS         0x6au  /* bias and references */
#define CEDAR_I2C_BIAS_HOST    2u

/* ------------------------------------------------------------------ */
/* Access helpers                                                      */
/* ------------------------------------------------------------------ */

/* Mask covering bits msb..lsb. */
CEDAR_INLINE uint32_t cedar_field_mask(unsigned msb, unsigned lsb)
{
    return (0xffffffffu >> (31u - msb)) & (0xffffffffu << lsb);
}

/*
 * Replace one bit field and keep the rest of the register.
 *
 * Always exactly one read (the DPORT-safe one) followed by one store,
 * even when the value does not change: the sequence of bus accesses is
 * part of the behaviour this code reproduces, and it is what a
 * register-trace comparison checks.  A value wider than the field is
 * cut to the
 * field, so a negative number lands as two's complement of the field
 * width.
 */
CEDAR_INLINE void cedar_reg_set_field(uint32_t addr, unsigned msb,
                                       unsigned lsb, uint32_t v)
{
    uint32_t mask = cedar_field_mask(msb, lsb);
    uint32_t old = cedar_hal_reg_read(addr);

    cedar_hal_reg_write(addr, (old & ~mask) | ((v << lsb) & mask));
}

/* One read, returning the field shifted down to bit 0. */
CEDAR_INLINE uint32_t cedar_reg_get_field(uint32_t addr, unsigned msb,
                                           unsigned lsb)
{
    return (cedar_hal_reg_read(addr) & cedar_field_mask(msb, lsb)) >> lsb;
}

#endif /* CEDAR_REG_H */
