// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Copyright (C) 2026 Espressif Systems (Shanghai) CO LTD
 */
#ifndef __fw_h__
#define __fw_h__

#define ESPWL_FW_DIR "espressif"

/* ESP8689 definitions */
#define ESP8689_HW_1_0_VERSION 0x1
#define ESP8689_HW_FW_FILE ESPWL_FW_DIR "/eagle.bin"

/* ESP32C6 definitions */
#define ESP32C6_HW_1_0_VERSION 0x1
#define ESP32C6_HW_FW_FILE ESPWL_FW_DIR "/esp32c6.bin"

/* ESP32E22 definitions */
#define ESP32E22_HW_1_0_VERSION 0x1
#define ESP32E22_HW_FW_FILE ESPWL_FW_DIR "/esp32e22.bin"

/* ESP32T2 definitions */
#define ESP32T2_HW_1_0_VERSION 0x1
#define ESP32T2_HW_FW_FILE ESPWL_FW_DIR "/esp32t2.bin"

/***************** Espressif Image Operations *****************/
#define IMAGE_MAX_SEGMENTS 16 /*!< Max count of segments in the image. */
#define BIN_FIRST_SEGMENT_OFFSET 0x18

/*
 * ESP chip ID
 */
enum esp_chip_id {
	ESP_CHIP_ID_ESP32 = 0x0000, /*!< chip ID: ESP32 */
	ESP_CHIP_ID_ESP32S2 = 0x0002, /*!< chip ID: ESP32-S2 */
	ESP_CHIP_ID_ESP32C3 = 0x0005, /*!< chip ID: ESP32-C3 */
	ESP_CHIP_ID_ESP32S3 = 0x0009, /*!< chip ID: ESP32-S3 */
	ESP_CHIP_ID_ESP32C2 = 0x000C, /*!< chip ID: ESP32-C2 */
	ESP_CHIP_ID_ESP32C6 = 0x000D, /*!< chip ID: ESP32-C6 */
	ESP_CHIP_ID_INVALID =
		0xFFFF /*!< Invalid chip ID (we defined it to make sure the esp_chip_id_t is 2 bytes size) */
};

/*
 *  Main header of binary image
 */
struct esp_img_hdr {
	uint8_t magic; /*!< Magic word ESP_IMAGE_HEADER_MAGIC */
	uint8_t segment_count; /*!< Count of memory segments */
	uint8_t spi_mode; /*!< flash read mode (esp_image_spi_mode_t as uint8_t) */
	uint8_t spi_speed
		: 4; /*!< flash frequency (esp_image_spi_freq_t as uint8_t) */
	uint8_t spi_size
		: 4; /*!< flash chip size (esp_image_flash_size_t as uint8_t) */
	uint32_t entry_addr; /*!< Entry address */
	uint8_t wp_pin; /*!< WP pin when SPI pins set via efuse (read by ROM bootloader,
                                * the IDF bootloader uses software to configure the WP
                                * pin and sets this field to 0xEE=disabled) */
	uint8_t spi_pin_drv
		[3]; /*!< Drive settings for the SPI flash pins (read by ROM bootloader) */
	enum esp_chip_id chip_id; /*!< Chip identification number */
	uint8_t min_chip_rev; /*!< Minimal chip revision supported by image
                                 * After the Major and Minor revision eFuses were introduced into the chips, this field is no longer used.
                                 * But for compatibility reasons, we keep this field and the data in it.
                                 * Use min_chip_rev_full instead.
                                 * The software interprets this as a Major version for most of the chips and as a Minor version for the ESP32-C3.
                                 */
	uint16_t min_chip_rev_full; /*!< Minimal chip revision supported by image, in format: major * 100 + minor */
	uint16_t max_chip_rev_full; /*!< Maximal chip revision supported by image, in format: major * 100 + minor */
	uint8_t reserved
		[4]; /*!< Reserved bytes in additional header space, currently unused */
	uint8_t hash_appended; /*!< If 1, a SHA256 digest "simple hash" (of the entire image) is appended after the checksum.
                                 * Included in image length. This digest
                                 * is separate to secure boot and only used for detecting corruption.
                                 * For secure boot signed images, the signature
                                 * is appended after this (and the simple hash is included in the signed data). */
};

/*
 * Binary image blocks
 */
struct esp_img_blk_hdr {
	uint32_t addr;
	uint32_t len;
};

struct esp_img_blk {
	uint32_t load_addr; /*!< Address of segment */
	uint32_t data_len; /*!< Length of data */
	uint8_t *data;
};

/*
 * firmware suit
 */
struct esp_fw_suit {
	uint32_t fw_magic;
	uint32_t start_addr;
	uint32_t fw_pieces;
	struct esp_img_blk blocks[IMAGE_MAX_SEGMENTS];
};

enum esp_fw_state {
	ESP_NO_FW,
	ESP_FW_LOADING,
	ESP_FW_DL_DONE,
	ESP_FW_ALIVE,
};

struct espwl;
int espwl_run_firmware(struct espwl *wpub);

#endif /* __fw_h__ */
