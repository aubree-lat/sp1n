# SPDX-License-Identifier: BSD-3-Clause
# Galaxy S23 Ultra: one stream for programs -> the two speaker amplifiers on the first TDM port
include(`audioreach/audioreach.m4')
include(`audioreach/stream-subgraph.m4')
include(`audioreach/device-subgraph.m4')
include(`util/route.m4')
include(`util/mixer.m4')
include(`audioreach/tokens.m4')
STREAM_SG_PCM_ADD(audioreach/subgraph-stream-vol-playback.m4, FRONTEND_DAI_MULTIMEDIA1,
	`S16_LE', 48000, 48000, 2, 2,
	0x00004001, 0x00004001, 0x00006001, `110000')
dnl settings: Android's own (acdb_cal.acdb): master, 4 slots of 32 bit, slots 0 and 1, short sync, data 1 clock later, second lane
DEVICE_AUDIO_IF_SG_ADD(audioreach/subgraph-device-audio-if-playback.m4, `Primary TDM0', PRIMARY_TDM_RX_0,
	`S16_LE', 48000, 48000, 2, 2,
	LPAIF_INTF_TYPE_LPAIF, 0, 0, DATA_FORMAT_FIXED_POINT,
	0x00004040, 0x00004040, 0x00006040, `PRIMARY_TDM_RX_0',
	AUDIO_IF_SYNC_SRC_INTERNAL, AUDIO_IF_CTRL_DATA_OE_DISABLE,
	0x3, 4, 32,
	AUDIO_IF_INTF_MODE_TDM, AUDIO_IF_FRAME_SYNC_MODE_SHORT_SYNC,
	AUDIO_IF_CTRL_INVERT_SYNC_PULSE_DISABLE,
	AUDIO_IF_CTRL_SYNC_DATA_DELAY_ENABLE,
	AUDIO_IF_TYPE_QAIF, AUDIO_IF_LANE_MASK_1, 0,
	AUDIO_IF_I_BIT_CLK_EN, AUDIO_IF_INT_CLK_NORMAL,
	AUDIO_IF_EXT_CLK_NORMAL)
STREAM_DEVICE_PLAYBACK_MIXER(PRIMARY_TDM_RX_0, ``PRIMARY_TDM_RX_0'', ``MultiMedia1'')
STREAM_DEVICE_PLAYBACK_ROUTE(PRIMARY_TDM_RX_0, ``PRIMARY_TDM_RX_0 Audio Mixer'', ``MultiMedia1, stream0.logger1'')
