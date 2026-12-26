/**
 * @file        rc522.h
 * @brief       RC522 card reader, for MIFARE Classic, Ultralight and NTAG, on the STM32 HAL.
 *
 * @author      Nima Askari (NimaLTD)
 * @website     https://nimaltd.com
 * @email       nima.askari@gmail.com
 * @github      https://www.github.com/nimaltd
 * @linkedin    https://www.linkedin.com/in/nimaltd
 * @youtube     https://www.youtube.com/@nimaltd
 * @instagram   https://instagram.com/github.nimaltd
 *
 * @copyright   (c) 2026 Nima Askari (NimaLTD)
 *              SPDX-License-Identifier: Apache-2.0
 *              See LICENSE.md in the project root for the full license text.
 */

#ifndef RC522_H
#define RC522_H

/*
 * ****************************************************************************************************
 * Includes
 * ****************************************************************************************************
*/

#include <stdbool.h>
#include <stdint.h>

#include "main.h"
#include "rc522_version.h"

#ifdef __cplusplus
extern "C"
{
#endif

/*
 * ****************************************************************************************************
 * Macros
 * ****************************************************************************************************
*/

#define RC522_UID_SIZE          10U /**< Room for the longest number a card has.                */
#define RC522_KEY_SIZE          6U  /**< Bytes in a key of a MIFARE Classic.                    */
#define RC522_PASSWORD_SIZE     4U  /**< Bytes in the password of an NTAG.                      */
#define RC522_BLOCK_SIZE        16U /**< The largest block: 16 bytes on a Classic, else 4.      */

/*
 * ****************************************************************************************************
 * Types
 * ****************************************************************************************************
*/

/*****************************************************************************************************/
/**
 * @brief What a call returns.
 */
typedef enum
{
    RC522_ERR_NONE      = 0, /**< Done, or a job was started.                                  */
    RC522_ERR_INVALID   = 1, /**< No init, an SPI set up wrong, or a value out of range.       */
    RC522_ERR_BUSY      = 2, /**< A job runs.                                                  */
    RC522_ERR_SPI       = 3, /**< The HAL refused or timed out a transfer.                     */
    RC522_ERR_NO_DEVICE = 4, /**< The reader does not answer as one.                           */
    RC522_ERR_NO_CARD   = 5, /**< No new card, or the card was taken away.                     */
    RC522_ERR_CARD      = 6, /**< The card's answer came with a bit wrong. Try again.          */
    RC522_ERR_KEY       = 7, /**< The card did not take the key or the password.               */
    RC522_ERR_REFUSED   = 8, /**< The card does not let this block be read or written.         */
    RC522_ERR_TIMEOUT   = 9, /**< The reader did not come to an end.                           */

} rc522_err_t;

/*****************************************************************************************************/
/**
 * @brief What a card is.
 */
typedef enum
{
    RC522_CARD_OTHER      = 0, /**< Only its number can be read: DESFire, a bank card, a phone.  */
    RC522_CARD_MINI       = 1, /**< MIFARE Classic Mini, 224 bytes.                              */
    RC522_CARD_CLASSIC_1K = 2, /**< MIFARE Classic 1K, 752 bytes.                                */
    RC522_CARD_CLASSIC_4K = 3, /**< MIFARE Classic 4K, 3440 bytes.                               */
    RC522_CARD_ULTRALIGHT = 4, /**< MIFARE Ultralight, 48 bytes.                                 */
    RC522_CARD_NTAG213    = 5, /**< NTAG213, 144 bytes.                                          */
    RC522_CARD_NTAG215    = 6, /**< NTAG215, 504 bytes.                                          */
    RC522_CARD_NTAG216    = 7, /**< NTAG216, 888 bytes.                                          */

} rc522_card_t;

/*****************************************************************************************************/
/**
 * @brief Which of a sector's two keys. The values are the card's own commands.
 */
typedef enum
{
    RC522_KEY_A = 0x60, /**< Key A. */
    RC522_KEY_B = 0x61, /**< Key B. */

} rc522_key_t;

/*****************************************************************************************************/
/**
 * @brief The card that was found last.
 */
typedef struct
{
    uint8_t      uid[RC522_UID_SIZE]; /**< Its number.                                       */
    uint8_t      uid_len;             /**< How many bytes that is: 4, 7 or 10.               */
    uint8_t      sak;                 /**< The byte by which a card says what it is.         */
    rc522_card_t card;                /**< What it is.                                       */
    uint16_t     size;                /**< The bytes rc522_read() and rc522_write() reach.   */

} rc522_data_t;

/*****************************************************************************************************/
/**
 * @brief What is known of the reader.
 */
typedef struct
{
    uint8_t version; /**< 0x91 or 0x92 from NXP. A copy of the chip has another. */

} rc522_info_t;

/*****************************************************************************************************/
/**
 * @brief What the library keeps for itself. Not yours to read or to change.
 */
typedef struct
{
    SPI_HandleTypeDef *hspi;                         /**< The SPI. NULL until rc522_init() works.  */
    GPIO_TypeDef      *cs_port;                      /**< The port of the chip select pin.         */
    const uint8_t     *source;                       /**< The caller's bytes to write.             */
    uint8_t           *target;                       /**< Where the bytes that are read go.        */
    uint32_t          start;                         /**< HAL_GetTick() when the step began.       */
    uint16_t          cs_pin;                        /**< The chip select pin, a GPIO_PIN_ value.  */
    uint16_t          address;                       /**< Where the job begins, or its block.      */
    uint16_t          len;                           /**< The bytes it is about.                   */
    uint16_t          done;                          /**< How many of them are done.               */
    rc522_err_t       result;                        /**< How the last job ended.                  */
    rc522_key_t       key_type;                      /**< Which key it is.                         */
    uint8_t           key[RC522_KEY_SIZE];           /**< The key for a Classic.                   */
    uint8_t           password[RC522_PASSWORD_SIZE]; /**< The password for an NTAG.                */
    bool              has_password;                  /**< There is one.                            */
    bool              raw;                           /**< The job is about one block, by number.   */
    bool              loaded;                        /**< block has what the card holds.           */
    bool              refused;                       /**< The card did not take the key.           */
    bool              again;                         /**< The card was called once already.        */
    uint8_t           job;                           /**< What the job is.                         */
    uint8_t           step;                          /**< What it is doing.                        */
    uint8_t           link;                          /**< Where the card is with the reader.       */
    uint8_t           sector;                        /**< The sector that is open.                 */
    uint8_t           level;                         /**< Which part of the number.                */
    uint8_t           known;                         /**< How many bits of that part are known.    */
    uint8_t           part[5];                       /**< That part, and its check byte.           */
    uint8_t           block[RC522_BLOCK_SIZE];       /**< The block on its way to the card.        */

} rc522_priv_t;

/*****************************************************************************************************/
/**
 * @brief One reader. Declare one for each and hand it to rc522_init().
 */
typedef struct
{
    rc522_data_t data; /**< The card, for you to read. */
    rc522_info_t info; /**< The reader.                */
    rc522_priv_t priv; /**< The library's own.         */

} rc522_t;

/*
 * ****************************************************************************************************
 * Public function prototypes
 * ****************************************************************************************************
*/

/*****************************************************************************************************/
/**
 * @brief Set up one reader, and check that it answers.
 */
rc522_err_t rc522_init(rc522_t *handle, SPI_HandleTypeDef *hspi, GPIO_TypeDef *cs_port,
                       uint16_t cs_pin);

/*****************************************************************************************************/
/**
 * @brief Set the key for MIFARE Classic cards. After rc522_init() it is key A as cards come, all 0xFF.
 */
rc522_err_t rc522_set_key(rc522_t *handle, rc522_key_t type, const uint8_t key[RC522_KEY_SIZE]);

/*****************************************************************************************************/
/**
 * @brief Set the password for NTAG cards that have one, or NULL for none.
 */
rc522_err_t rc522_set_password(rc522_t *handle, const uint8_t password[RC522_PASSWORD_SIZE]);

/*****************************************************************************************************/
/**
 * @brief Look once for a card that was not there before.
 */
rc522_err_t rc522_find(rc522_t *handle);

/*****************************************************************************************************/
/**
 * @brief Read from the card's own memory. Address 0 is the first byte that is yours.
 */
rc522_err_t rc522_read(rc522_t *handle, uint16_t address, void *data, uint16_t len);

/*****************************************************************************************************/
/**
 * @brief Write to the card's own memory. Address 0 is the first byte that is yours.
 */
rc522_err_t rc522_write(rc522_t *handle, uint16_t address, const void *data, uint16_t len);

/*****************************************************************************************************/
/**
 * @brief Read one block by the card's own number for it: 16 bytes on a Classic, else 4.
 */
rc522_err_t rc522_read_block(rc522_t *handle, uint8_t block, uint8_t data[RC522_BLOCK_SIZE]);

/*****************************************************************************************************/
/**
 * @brief Write one block by the card's own number for it: 16 bytes on a Classic, else 4.
 */
rc522_err_t rc522_write_block(rc522_t *handle, uint8_t block, const uint8_t *data);

/*****************************************************************************************************/
/**
 * @brief rc522_find() as a job. Returns at once, and rc522_process() moves it on.
 */
rc522_err_t rc522_find_nb(rc522_t *handle);

/*****************************************************************************************************/
/**
 * @brief rc522_read() as a job. Returns at once, and rc522_process() moves it on.
 */
rc522_err_t rc522_read_nb(rc522_t *handle, uint16_t address, void *data, uint16_t len);

/*****************************************************************************************************/
/**
 * @brief rc522_write() as a job. Returns at once, and rc522_process() moves it on.
 */
rc522_err_t rc522_write_nb(rc522_t *handle, uint16_t address, const void *data, uint16_t len);

/*****************************************************************************************************/
/**
 * @brief rc522_read_block() as a job. Returns at once, and rc522_process() moves it on.
 */
rc522_err_t rc522_read_block_nb(rc522_t *handle, uint8_t block, uint8_t data[RC522_BLOCK_SIZE]);

/*****************************************************************************************************/
/**
 * @brief rc522_write_block() as a job. Returns at once, and rc522_process() moves it on.
 */
rc522_err_t rc522_write_block_nb(rc522_t *handle, uint8_t block, const uint8_t *data);

/*****************************************************************************************************/
/**
 * @brief Move the job on, and say how it goes: RC522_ERR_BUSY while it runs, then how it ended.
 */
rc522_err_t rc522_process(rc522_t *handle);

#ifdef __cplusplus
}
#endif

#endif /* RC522_H */
