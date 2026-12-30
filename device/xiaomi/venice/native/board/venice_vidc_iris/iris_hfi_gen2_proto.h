// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * iris_hfi_gen2_proto.h — Mainline Linux 6.15+ Qualcomm Iris HFI Gen2 Wire Protocol.
 *
 * Strictly follows drivers/media/platform/qcom/iris/ (VPU33/VPU35/VPU4x/VPU5x
 * asynchronous packet queue protocol). NO deprecated qcom-venus HFI Gen1 code.
 */
#ifndef HAKIOS_IRIS_HFI_GEN2_PROTO_H
#define HAKIOS_IRIS_HFI_GEN2_PROTO_H

#include <stdint.h>
#include <stddef.h>

/* -------------------------------------------------------------------------
 * 1. Driver Error Codes (negative values returned by APIs)
 * ------------------------------------------------------------------------- */
#define IRIS_OK                         0
#define IRIS_ERR_INVAL                  1
#define IRIS_ERR_NOMEM                  2
#define IRIS_ERR_BUSY                   3
#define IRIS_ERR_QUEUE_FULL             4
#define IRIS_ERR_QUEUE_EMPTY            5
#define IRIS_ERR_MALFORMED              6
#define IRIS_ERR_BAD_STATE              7
#define IRIS_ERR_TIMEOUT                8
#define IRIS_ERR_FW_ERROR               9
#define IRIS_ERR_SECURE_UNAVAILABLE     10
#define IRIS_ERR_UNSUPPORTED            11
#define IRIS_ERR_OVERFLOW               12
#define IRIS_ERR_NO_FW                  13
#define IRIS_ERR_RESET_REQUIRED         14

/* -------------------------------------------------------------------------
 * 2. Interface Queue Table & Ring Headers (shared coherent memory in cb-ns)
 * ------------------------------------------------------------------------- */
#define IRIS_IFACEQ_TABLE_VERSION       0x00000001u
#define IRIS_IFACEQ_CMD_IDX             0u
#define IRIS_IFACEQ_MSG_IDX             1u
#define IRIS_IFACEQ_DBG_IDX             2u
#define IRIS_IFACEQ_NUM_Q               3u

#define IRIS_QHDR_STATUS_ENABLED        0x00000001u
#define IRIS_QHDR_TX_RX_TYPE_MASK       0x01010000u
#define IRIS_QHDR_TYPE_CMD              0x00000000u
#define IRIS_QHDR_TYPE_MSG              0x00000001u
#define IRIS_QHDR_TYPE_DBG              0x00000002u

/* 14 x u32 = 56 bytes */
struct iris_hfi_queue_table_header {
	uint32_t version;
	uint32_t size;
	uint32_t qhdr0_offset;
	uint32_t qhdr_size;
	uint32_t num_q;
	uint32_t num_active_q;
	uint32_t reserved[8];
};

/* 14 x u32 = 56 bytes; q_size, read_idx & write_idx are in 32-bit DWORD units! */
struct iris_hfi_queue_header {
	uint32_t status;
	uint32_t start_addr;       /* IOVA in cb-ns (32-bit VPU space) */
	uint32_t type;             /* IRIS_QHDR_TX_RX_TYPE_MASK | IRIS_QHDR_TYPE_* */
	uint32_t q_size;           /* Ring size in 32-bit DWORDS (bytes / 4)! */
	uint32_t pkt_size;         /* 0 = variable-length HFI Gen2 packets */
	uint32_t pkt_drop_cnt;
	uint32_t rx_wm;
	uint32_t tx_wm;
	uint32_t rx_req;
	uint32_t tx_req;
	uint32_t rx_hdr;
	uint32_t tx_hdr;
	uint32_t read_idx;         /* Consumer index in DWORDS [0, q_size/4) */
	uint32_t write_idx;        /* Producer index in DWORDS [0, q_size/4) */
};

/* -------------------------------------------------------------------------
 * 3. HFI Gen2 Packet Envelope (iris_hfi_gen2_packet.h)
 * ------------------------------------------------------------------------- */
/* 5 x u32 = 20 bytes */
struct iris_hfi_header {
	uint32_t size;             /* Total packet bytes (header + all sub-packets) */
	uint32_t session_id;       /* 0 = system, >0 = session instance */
	uint32_t header_id;        /* Monotonic sequence ID */
	uint32_t reserved;
	uint32_t num_packets;      /* Count of embedded iris_hfi_packet entries */
};

/* 6 x u32 = 24 bytes */
struct iris_hfi_packet {
	uint32_t size;             /* Total sub-packet bytes (24 + payload bytes) */
	uint32_t type;             /* HFI_CMD_* / HFI_PROP_* / HFI_SYS_* / HFI_SESSION_* */
	uint32_t flags;            /* HFI_HOST_FLAGS_* or HFI_FW_FLAGS_* */
	uint32_t payload_info;     /* HFI_PAYLOAD_* */
	uint32_t port;             /* HFI_PORT_NONE / BITSTREAM / RAW */
	uint32_t packet_id;        /* Unique sub-packet sequence ID */
};

/* 16 x u32 = 64 bytes */
struct iris_hfi_buffer {
	uint32_t type;             /* HFI_BUFFER_* */
	uint32_t index;            /* Caller buffer slot index */
	uint64_t base_address;     /* IOVA in cb-ns-bitstream / cb-ns-pxl / cb-ns */
	uint32_t addr_offset;      /* Byte offset from base_address */
	uint32_t buffer_size;      /* Total allocated capacity in bytes */
	uint32_t data_offset;      /* Valid payload start offset */
	uint32_t data_size;        /* Valid payload length in bytes */
	uint64_t timestamp;        /* Presentation timestamp (us) */
	uint32_t flags;            /* HFI_BUF_FW_FLAG_* / HFI_BUF_HOST_FLAG_* */
	uint32_t reserved[5];
};

/* 4 x u32 = 16 bytes (DBG queue header: hfi_debug_header) */
struct iris_hfi_debug_header {
	uint32_t size;             /* Total debug packet bytes (16 + ASCII log payload, <= 4096) */
	uint32_t debug_level;
	uint32_t reserved[2];
};

/* Compile-time ABI guards (pure C11 compatible) */
_Static_assert(sizeof(struct iris_hfi_queue_table_header) == 56u, "queue table header size");
_Static_assert(sizeof(struct iris_hfi_queue_header) == 56u, "queue header size");
_Static_assert(sizeof(struct iris_hfi_header) == 20u, "hfi gen2 header size");
_Static_assert(sizeof(struct iris_hfi_packet) == 24u, "hfi gen2 packet size");
_Static_assert(sizeof(struct iris_hfi_buffer) == 64u, "hfi gen2 buffer size");
_Static_assert(sizeof(struct iris_hfi_debug_header) == 16u, "hfi gen2 debug header size");

/* -------------------------------------------------------------------------
 * 4. HFI Gen2 Command, Property, Event & Error IDs (iris_hfi_gen2_defines.h)
 * ------------------------------------------------------------------------- */
#define HFI_CMD_BEGIN                   0x01000000u
#define HFI_CMD_INIT                    0x01000001u
#define HFI_CMD_POWER_COLLAPSE          0x01000002u
#define HFI_CMD_OPEN                    0x01000003u
#define HFI_CMD_CLOSE                   0x01000004u
#define HFI_CMD_START                   0x01000005u
#define HFI_CMD_STOP                    0x01000006u
#define HFI_CMD_DRAIN                   0x01000007u
#define HFI_CMD_RESUME                  0x01000008u
#define HFI_CMD_BUFFER                  0x01000009u
#define HFI_CMD_SUBSCRIBE_MODE          0x0100000au
#define HFI_CMD_SETTINGS_CHANGE         0x0100000bu
#define HFI_CMD_FLUSH                   0x0100000cu
#define HFI_CMD_END                     0x010000ffu

#define HFI_PROP_BEGIN                  0x03000000u
#define HFI_PROP_IMAGE_VERSION          0x03000001u
#define HFI_PROP_CODEC                  0x03000002u
#define HFI_PROP_RESOLUTION             0x03000003u
#define HFI_PROP_BITSTREAM_RESOLUTION   0x03000004u
#define HFI_PROP_CROP_OFFSETS           0x03000005u
#define HFI_PROP_COLOR_FORMAT           0x03000006u
#define HFI_PROP_BIT_DEPTH              0x03000007u
#define HFI_PROP_PROFILE                0x03000008u
#define HFI_PROP_LEVEL                  0x03000009u
#define HFI_PROP_TIER                   0x0300000au
#define HFI_PROP_BUFFER_COUNT_ACTUAL    0x0300000bu
#define HFI_PROP_BUFFER_COUNT_MIN       0x0300000cu
#define HFI_PROP_BUFFER_SIZE            0x0300000du
#define HFI_PROP_FRAME_RATE             0x0300000eu
#define HFI_PROP_BITRATE                0x0300000fu
#define HFI_PROP_LINEAR_STRIDE_SCANLINE 0x03000010u
#define HFI_PROP_LUMA_CHROMA_OFFSET     0x03000011u
#define HFI_PROP_SIGNAL_COLOR_INFO      0x03000012u
#define HFI_PROP_STAGE                  0x03000013u
#define HFI_PROP_PIPE                   0x03000014u
#define HFI_PROP_GOP_SIZE               0x03000015u
#define HFI_PROP_RC_MODE                0x03000016u
#define HFI_PROP_HEADER_MODE            0x03000017u
#define HFI_PROP_COMV_BUFFER_COUNT      0x03000018u
#define HFI_PROP_PIC_ORDER_CNT_TYPE     0x03000019u
#define HFI_PROP_END                    0x030000ffu

#define HFI_INFORMATION_BEGIN           0x04000000u
#define HFI_INFO_UNSUPPORTED            0x04000001u
#define HFI_INFO_DATA_CORRUPT           0x04000002u
#define HFI_INFO_BUFFER_OVERFLOW        0x04000003u
#define HFI_INFO_PORT_SETTINGS_CHANGED  0x04000004u

#define HFI_ERROR_BEGIN                 0x05000000u
#define HFI_SYS_ERROR_WD_TIMEOUT        0x05000001u
#define HFI_SYS_ERROR_FATAL             0x05000002u
#define HFI_SYS_ERROR_HW_FAULT          0x05000003u
#define HFI_SESSION_ERROR_NOC           0x05000101u
#define HFI_SESSION_ERROR_OVERLOAD      0x05000102u
#define HFI_SESSION_ERROR_INVALID_STATE 0x05000103u
#define HFI_SESSION_ERROR_UNSUPPORTED   0x05000104u
#define HFI_SESSION_ERROR_RESOURCES     0x05000105u

/* -------------------------------------------------------------------------
 * 5. Ports, Buffer Types, Flags, Payload Info & Codecs
 * ------------------------------------------------------------------------- */
#define HFI_PORT_NONE                   0x0u
#define HFI_PORT_BITSTREAM              0x1u
#define HFI_PORT_RAW                    0x2u

#define HFI_BUFFER_NONE                 0x0u
#define HFI_BUFFER_BITSTREAM            0x1u
#define HFI_BUFFER_RAW                  0x2u
#define HFI_BUFFER_BIN                  0x3u
#define HFI_BUFFER_COMV                 0x4u
#define HFI_BUFFER_NON_COMV             0x5u
#define HFI_BUFFER_LINE                 0x6u
#define HFI_BUFFER_ARP                  0x7u
#define HFI_BUFFER_DPB                  0x8u
#define HFI_BUFFER_VPSS                 0x9u
#define HFI_BUFFER_PERSIST              0xau

/* Host -> FW packet flags */
#define HFI_HOST_FLAGS_NONE             0x00000000u
#define HFI_HOST_FLAGS_INTR_REQUIRED    0x00000001u
#define HFI_HOST_FLAGS_RESPONSE_REQ     0x00000002u
#define HFI_HOST_FLAGS_NON_DISCARDABLE  0x00000004u
#define HFI_HOST_FLAGS_GET_PROPERTY     0x00000008u

/* FW -> Host packet flags */
#define HFI_FW_FLAGS_SUCCESS            0x00000001u
#define HFI_FW_FLAGS_INFORMATION        0x00000002u
#define HFI_FW_FLAGS_SESSION_ERROR      0x00000004u
#define HFI_FW_FLAGS_SYSTEM_ERROR       0x00000008u

/* Buffer flags */
#define HFI_BUF_HOST_FLAG_RELEASE       0x00000001u
#define HFI_BUF_HOST_FLAG_EOS           0x00000002u
#define HFI_BUF_HOST_FLAG_CODECCONFIG   0x00000004u
#define HFI_BUF_HOST_FLAG_SECURE        0x00000008u /* Forbidden in EL1! */
#define HFI_BUF_FW_FLAG_LAST            0x00000100u
#define HFI_BUF_FW_FLAG_DATA_CORRUPT    0x00000200u
#define HFI_BUF_FW_FLAG_DROP            0x00000400u
#define HFI_BUF_FW_FLAG_RELEASE_DONE    0x00000800u
#define HFI_BUF_FW_FLAG_KEYFRAME        0x00001000u

/* Payload info encoding */
#define HFI_PAYLOAD_NONE                0u
#define HFI_PAYLOAD_U32                 1u
#define HFI_PAYLOAD_S32                 2u
#define HFI_PAYLOAD_U64                 3u
#define HFI_PAYLOAD_STRUCTURE           4u
#define HFI_PAYLOAD_BLOB                5u
#define HFI_PAYLOAD_STRING              6u
#define HFI_PAYLOAD_Q16                 7u
#define HFI_PAYLOAD_U32_ENUM            8u
#define HFI_PAYLOAD_32_PACKED           9u
#define HFI_PAYLOAD_U32_ARRAY           10u
#define HFI_PAYLOAD_S32_ARRAY           11u
#define HFI_PAYLOAD_U32_RANGE           12u
#define HFI_PAYLOAD_S32_RANGE           13u

/* Codec IDs */
#define HFI_CODEC_DECODE_AVC            0x00000001u
#define HFI_CODEC_DECODE_HEVC           0x00000002u
#define HFI_CODEC_DECODE_VP9            0x00000003u
#define HFI_CODEC_DECODE_AV1            0x00000004u
#define HFI_CODEC_ENCODE_AVC            0x00010001u
#define HFI_CODEC_ENCODE_HEVC           0x00010002u

/* Raw pixel formats */
#define HFI_COLOR_FMT_NV12              0x00000001u
#define HFI_COLOR_FMT_NV12_UBWC         0x00000002u
#define HFI_COLOR_FMT_P010              0x00000003u
#define HFI_COLOR_FMT_P010_UBWC         0x00000004u

/* Bit depths */
#define HFI_BIT_DEPTH_8                 0u
#define HFI_BIT_DEPTH_10                1u

/* Pipeline / stage modes */
#define HFI_PIPE_1                      1u
#define HFI_PIPE_2                      2u
#define HFI_STAGE_1                     1u
#define HFI_STAGE_2                     2u

/* Signal color info packed payload */
struct iris_hfi_color_info {
	uint32_t primaries;        /* ISO/IEC 23091-2 / H.273 colour_primaries */
	uint32_t transfer;         /* transfer_characteristics */
	uint32_t matrix;           /* matrix_coeffs */
	uint32_t full_range;       /* 0 = video/limited, 1 = full */
};

/* Dynamic resolution / buffer requirement update payload */
struct iris_hfi_stream_info {
	uint32_t width;
	uint32_t height;
	uint32_t crop_left;
	uint32_t crop_top;
	uint32_t crop_width;
	uint32_t crop_height;
	uint32_t bit_depth;
	uint32_t color_format;
	uint32_t min_raw_count;
	uint32_t raw_buf_size;
	uint32_t min_bitstream_count;
	uint32_t bitstream_buf_size;
	struct iris_hfi_color_info color;
};

#endif /* HAKIOS_IRIS_HFI_GEN2_PROTO_H */
