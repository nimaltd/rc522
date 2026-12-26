/**
 * @file        rc522.c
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

/*
 * ****************************************************************************************************
 * Includes
 * ****************************************************************************************************
*/

#include "rc522.h"

#include <stddef.h>
#include <string.h>

#include "osal.h"

/*
 * ****************************************************************************************************
 * Macros
 * ****************************************************************************************************
*/

/* Registers of the reader. */
#define RC522_REG_COMMAND       0x01U
#define RC522_REG_COM_IRQ       0x04U
#define RC522_REG_ERROR         0x06U
#define RC522_REG_STATUS2       0x08U
#define RC522_REG_FIFO_DATA     0x09U
#define RC522_REG_FIFO_LEVEL    0x0AU
#define RC522_REG_CONTROL       0x0CU
#define RC522_REG_BIT_FRAMING   0x0DU
#define RC522_REG_COLL          0x0EU
#define RC522_REG_TX_CONTROL    0x14U
#define RC522_REG_TX_ASK        0x15U
#define RC522_REG_TIMER_MODE    0x2AU
#define RC522_REG_TIMER_SCALE   0x2BU
#define RC522_REG_TIMER_HIGH    0x2CU
#define RC522_REG_TIMER_LOW     0x2DU
#define RC522_REG_VERSION       0x37U

/* The first byte of a transfer: the register one bit up, and bit 7 set to read. */
#define RC522_READ              0x80U

/* Commands of the reader, and the bit it shows while it is not ready. */
#define RC522_COMMAND_IDLE      0x00U
#define RC522_COMMAND_TRANSCEIVE 0x0CU
#define RC522_COMMAND_AUTHENT   0x0EU
#define RC522_COMMAND_RESET     0x0FU
#define RC522_COMMAND_NOT_READY 0x10U

/* Bits of the other registers. */
#define RC522_IRQ_CLEAR         0x7FU
#define RC522_IRQ_ANSWER        0x30U   /**< An answer has ended, or the command.            */
#define RC522_IRQ_KEY           0x12U   /**< The command has ended, or something went wrong. */
#define RC522_IRQ_TIMER         0x01U
#define RC522_ERROR_BITS        0x1BU   /**< Overflow, collision, parity and protocol.       */
#define RC522_ERROR_COLLISION   0x08U
#define RC522_STATUS2_CRYPTO    0x08U
#define RC522_FIFO_FLUSH        0x80U
#define RC522_FIFO_LEVEL        0x7FU
#define RC522_CONTROL_BITS      0x07U
#define RC522_BIT_FRAMING_SEND  0x80U
#define RC522_COLL_NONE         0x20U
#define RC522_COLL_POSITION     0x1FU
#define RC522_TX_CONTROL_ON     0x83U   /**< Both antenna pins on, the second inverted.      */
#define RC522_TX_ASK_FULL       0x40U   /**< The full modulation that these cards want.      */
#define RC522_TIMER_MODE_AUTO   0x80U   /**< It starts by itself when a frame has gone out.  */

/* The reader's timer counts steps of 25 us: 339 clocks of 13.56 MHz, which is twice this
   and 1. A card answers a call within 0.1 ms, and a command in 10 ms at most. */
#define RC522_TIMER_SCALE_25US  169U
#define RC522_WAIT_CALL         39U     /**< 1 ms.  */
#define RC522_WAIT_COMMAND      599U    /**< 15 ms. */

/* The time in which the timer must have ended a step, whatever the card does. */
#define RC522_STEP_MS           40U

/* The time for the reader to start, and the 5 ms a card needs without the field to forget
   all, and in it to be ready. Two ticks 6 apart are more than 5 ms apart. */
#define RC522_START_MS          50U
#define RC522_FIELD_MS          6U

/* The longest frame takes some 30 us at 5 MHz, and under 5 ms at the slowest clock. */
#define RC522_SPI_TIMEOUT_MS    20U

/* The longest frame: a block, and its check bytes. */
#define RC522_CRC_SIZE          2U
#define RC522_FRAME_SIZE        (RC522_BLOCK_SIZE + RC522_CRC_SIZE)

/* What a card is told. */
#define RC522_CARD_REQUEST      0x26U   /**< Is there one that was not halted?     */
#define RC522_CARD_WAKE         0x52U   /**< Is there one at all?                  */
#define RC522_CARD_SELECT       0x93U   /**< And two more for each further part.   */
#define RC522_CARD_HALT         0x50U
#define RC522_CARD_READ         0x30U   /**< 16 bytes.                             */
#define RC522_CARD_READ_PAGES   0x3AU   /**< From one page to another, on an NTAG. */
#define RC522_CARD_WRITE        0xA0U   /**< 16 bytes, which follow.               */
#define RC522_CARD_WRITE_PAGE   0xA2U   /**< 4 bytes.                              */
#define RC522_CARD_VERSION      0x60U
#define RC522_CARD_PASSWORD     0x1BU

/* What it answers. */
#define RC522_CARD_YES          0x0AU
#define RC522_CARD_BITS_WRONG   0x01U   /**< In a no: the frame came with a bit wrong.  */
#define RC522_CARD_MORE         0x04U   /**< In a SAK: this was not all of the number.  */
#define RC522_CARD_PART         0x88U   /**< In place of the first byte of such a part. */

/* A frame of 7 bits, by which a card is called. */
#define RC522_SHORT_FRAME       7U

/* The number of a card comes in parts of 4 bytes, up to three of them. */
#define RC522_PART_SIZE         4U
#define RC522_PART_BITS         32U
#define RC522_LEVELS            3U

/* A Classic has sectors of 4 blocks, and from block 128 on of 16. The last block of each
   has its keys, and block 0 is the maker's. */
#define RC522_SMALL_SECTORS     32U
#define RC522_SMALL_BLOCKS      4U
#define RC522_LARGE_BLOCKS      16U
#define RC522_LARGE_FROM        128U

/* The other cards have pages of 4 bytes, and the first that is free is page 4. */
#define RC522_PAGE_SIZE         4U
#define RC522_FIRST_PAGE        4U

/* No sector is open. */
#define RC522_SECTOR_NONE       0xFFU

/*
 * ****************************************************************************************************
 * Types
 * ****************************************************************************************************
*/

/*****************************************************************************************************/
/**
 * @brief What a job is.
 */
typedef enum
{
    RC522_JOB_FIND  = 0, /**< Look for a new card.   */
    RC522_JOB_READ  = 1, /**< Read from the card.    */
    RC522_JOB_WRITE = 2, /**< Write to the card.     */

} rc522_job_t;

/*****************************************************************************************************/
/**
 * @brief Where the card that was found is with the reader.
 */
typedef enum
{
    RC522_LINK_NONE  = 0, /**< There is none.                                           */
    RC522_LINK_LOST  = 1, /**< It has to be called again, by the number that is known.  */
    RC522_LINK_AWAKE = 2, /**< It listens.                                              */

} rc522_link_t;

/*****************************************************************************************************/
/**
 * @brief What a job is doing: the frame that is out. The order is that of rc522_start().
 */
typedef enum
{
    RC522_STEP_IDLE     = 0,  /**< No job.                                                  */
    RC522_STEP_HALT     = 1,  /**< Tell the old card to be quiet until it leaves the field. */
    RC522_STEP_WAKE     = 2,  /**< Call every card, the quiet ones as well.                 */
    RC522_STEP_REQUEST  = 3,  /**< Call the new cards.                                      */
    RC522_STEP_NUMBER   = 4,  /**< Ask for a part of a card's number.                       */
    RC522_STEP_SELECT   = 5,  /**< Pick the card with that part.                            */
    RC522_STEP_VERSION  = 6,  /**< Ask what it is.                                          */
    RC522_STEP_KEY      = 7,  /**< Open a sector of a Classic with the key.                 */
    RC522_STEP_PASSWORD = 8,  /**< Open an NTAG with the password.                          */
    RC522_STEP_READ     = 9,  /**< Read a block, or some pages.                             */
    RC522_STEP_ASK      = 10, /**< Tell a Classic which block will be written.              */
    RC522_STEP_BLOCK    = 11, /**< Send that block.                                         */
    RC522_STEP_PAGE     = 12, /**< Write a page.                                            */

} rc522_step_t;

/*****************************************************************************************************/
/**
 * @brief What came back from a card.
 */
typedef struct
{
    uint8_t data[RC522_FRAME_SIZE]; /**< The bytes.                                         */
    uint8_t len;                    /**< How many came, which may be more than there is room. */
    uint8_t bits;                   /**< How many bits of the last one are valid, 0 for all. */
    uint8_t errors;                 /**< The reader's error bits.                           */
    uint8_t collision;              /**< Where two cards said different things.             */
    bool    crypto;                 /**< The reader and the card share a key.               */

} rc522_answer_t;

/*****************************************************************************************************/
/**
 * @brief The part of a read or write that one block, or a few pages, take.
 */
typedef struct
{
    uint8_t block;  /**< The first block.                    */
    uint8_t offset; /**< Where in it the bytes begin.        */
    uint8_t len;    /**< How many of the caller's bytes.     */

} rc522_piece_t;

/*****************************************************************************************************/
/**
 * @brief How much memory a card has.
 */
typedef struct
{
    uint16_t size;   /**< The bytes that are yours.                                   */
    uint16_t blocks; /**< The blocks of a Classic. The other cards refuse by themselves. */

} rc522_memory_t;

/*
 * ****************************************************************************************************
 * Constants
 * ****************************************************************************************************
*/

/** By rc522_card_t. */
static const rc522_memory_t rc522_memory[] =
{
    { 0U, 0U }, { 224U, 20U }, { 752U, 64U }, { 3440U, 256U },
    { 48U, 256U }, { 144U, 256U }, { 504U, 256U }, { 888U, 256U },
};

/*
 * ****************************************************************************************************
 * Private function prototypes
 * ****************************************************************************************************
*/

static rc522_err_t   rc522_wait(rc522_t *handle, rc522_err_t err);
static rc522_err_t   rc522_access(rc522_t *handle, rc522_job_t job, bool raw, uint16_t address,
                                  uint8_t *target, const uint8_t *source, uint16_t len);
static rc522_err_t   rc522_begin(rc522_t *handle, rc522_job_t job, rc522_step_t step);
static void          rc522_end(rc522_t *handle, rc522_err_t result);
static rc522_err_t   rc522_judge(rc522_t *handle, rc522_err_t err, const rc522_answer_t *answer,
                                 rc522_step_t *next);
static rc522_err_t   rc522_number(rc522_t *handle, const rc522_answer_t *answer,
                                  rc522_step_t *next);
static rc522_err_t   rc522_selected(rc522_t *handle, uint8_t sak, rc522_step_t *next);
static rc522_step_t  rc522_next(const rc522_t *handle);
static void          rc522_name(rc522_t *handle, rc522_card_t card);
static rc522_err_t   rc522_check(const rc522_answer_t *answer, uint8_t len);
static rc522_piece_t rc522_piece(const rc522_t *handle);
static uint8_t       rc522_pages(rc522_piece_t piece);
static bool          rc522_is_classic(const rc522_t *handle);
static bool          rc522_is_ntag(const rc522_t *handle);
static uint8_t       rc522_unit(const rc522_t *handle);
static uint8_t       rc522_sector(uint8_t block);
static bool          rc522_is_trailer(uint8_t block);
static bool          rc522_trailer_ok(const uint8_t *trailer);
static uint8_t       rc522_sum(const uint8_t *part);
static uint16_t      rc522_crc(const uint8_t *data, uint8_t len);
static rc522_err_t   rc522_start(rc522_t *handle, rc522_step_t step);
static rc522_err_t   rc522_send(rc522_t *handle, uint8_t command, const uint8_t *frame,
                                uint8_t len, uint8_t framing, uint16_t wait);
static rc522_err_t   rc522_receive(rc522_t *handle, rc522_answer_t *answer);
static rc522_err_t   rc522_set(const rc522_t *handle, uint8_t reg, uint8_t value);
static rc522_err_t   rc522_put(const rc522_t *handle, uint8_t reg, const uint8_t *data,
                               uint8_t len);
static rc522_err_t   rc522_get(const rc522_t *handle, const uint8_t *regs, uint8_t *data,
                               uint8_t len);
static rc522_err_t   rc522_transfer(const rc522_t *handle, uint8_t *tx, uint8_t *rx, uint16_t len);

/*
 * ****************************************************************************************************
 * Public function implementations
 * ****************************************************************************************************
*/

/*****************************************************************************************************/
/**
 * @brief Set up one reader, and check that it answers. Not from an interrupt.
 *
 * @param[out] handle   The reader's handle.
 * @param[in]  hspi     An SPI CubeMX has set up: 8 bits, CPOL Low, CPHA 1 Edge, 10 MHz at most.
 * @param[in]  cs_port  The port of the chip select pin, as GPIOA.
 * @param[in]  cs_pin   The chip select pin, as GPIO_PIN_4, a push pull output set high.
 * @return RC522_ERR_NONE, or the RC522_ERR_ value that says what went wrong.
 */
rc522_err_t rc522_init(rc522_t *handle, SPI_HandleTypeDef *hspi, GPIO_TypeDef *cs_port,
                       uint16_t cs_pin)
{
    static const uint8_t command_reg = RC522_REG_COMMAND;
    static const uint8_t version_reg = RC522_REG_VERSION;

    rc522_err_t err     = RC522_ERR_INVALID;
    uint8_t     command = 0U;
    uint32_t    start;
    uint32_t    elapsed;

    assert_param(handle != NULL);
    assert_param(hspi != NULL);
    assert_param(cs_port != NULL);

    /* No SPI marks the handle as not set up, and every call refuses it. Zeros are no card,
       no password and no job. */
    (void)memset(handle, 0, sizeof(*handle));
    (void)memset(handle->priv.key, 0xFF, sizeof(handle->priv.key));
    handle->priv.key_type = RC522_KEY_A;
    handle->priv.result   = RC522_ERR_NO_CARD;

    /* Runs once. A check that fails breaks out to the one return at the end. */
    do
    {
        /* CubeMX's own choice on some families is 4 bits. */
        if ((hspi->Init.CLKPolarity != SPI_POLARITY_LOW) ||
            (hspi->Init.CLKPhase != SPI_PHASE_1EDGE) || (hspi->Init.DataSize != SPI_DATASIZE_8BIT))
        {
            break;
        }

        handle->priv.hspi    = hspi;
        handle->priv.cs_port = cs_port;
        handle->priv.cs_pin  = cs_pin;

        HAL_GPIO_WritePin(cs_port, cs_pin, GPIO_PIN_SET);

        err = rc522_set(handle, RC522_REG_COMMAND, RC522_COMMAND_RESET);
        if (err != RC522_ERR_NONE)
        {
            break;
        }

        /* A reset turns the field off. It has to stay off a while: a card that was on the
           reader all along would else be where the program before left it. */
        start = HAL_GetTick();
        do
        {
            osal_pause();
            elapsed = HAL_GetTick() - start;
            err     = rc522_get(handle, &command_reg, &command, 1U);
        }
        while ((err == RC522_ERR_NONE) && (elapsed <= RC522_START_MS) &&
               ((elapsed < RC522_FIELD_MS) || ((command & RC522_COMMAND_NOT_READY) != 0U)));

        if (err == RC522_ERR_NONE)
        {
            err = rc522_get(handle, &version_reg, &handle->info.version, 1U);
        }

        if (err != RC522_ERR_NONE)
        {
            break;
        }

        /* With nothing there the line stays low or high. The copies of the chip have
           versions of their own, so any other will do. */
        if ((handle->info.version == 0x00U) || (handle->info.version == 0xFFU))
        {
            err = RC522_ERR_NO_DEVICE;
            break;
        }

        /* A card that is there starts with the field. */
        err = rc522_set(handle, RC522_REG_TX_CONTROL, RC522_TX_CONTROL_ON);
        osal_delay_ms(RC522_FIELD_MS);
    }
    while (false);

    if (err != RC522_ERR_NONE)
    {
        handle->priv.hspi = NULL;
    }

    return err;
}

/*****************************************************************************************************/
/**
 * @brief Set the key for MIFARE Classic cards. Not while a job runs.
 *
 * @param[in,out] handle  Handle from rc522_init().
 * @param[in]     type    RC522_KEY_A or RC522_KEY_B.
 * @param[in]     key     Its 6 bytes.
 * @return RC522_ERR_NONE, RC522_ERR_INVALID or RC522_ERR_BUSY.
 */
rc522_err_t rc522_set_key(rc522_t *handle, rc522_key_t type, const uint8_t key[RC522_KEY_SIZE])
{
    rc522_err_t err = RC522_ERR_INVALID;

    assert_param(handle != NULL);
    assert_param(key != NULL);

    if ((handle->priv.hspi != NULL) && ((type == RC522_KEY_A) || (type == RC522_KEY_B)))
    {
        if (handle->priv.step != (uint8_t)RC522_STEP_IDLE)
        {
            err = RC522_ERR_BUSY;
        }
        else
        {
            (void)memcpy(handle->priv.key, key, RC522_KEY_SIZE);
            handle->priv.key_type = type;

            /* The sector that is open was opened with the key before. */
            handle->priv.sector = RC522_SECTOR_NONE;
            err                 = RC522_ERR_NONE;
        }
    }

    return err;
}

/*****************************************************************************************************/
/**
 * @brief Set the password for NTAG cards that have one. Not while a job runs.
 *
 * @param[in,out] handle    Handle from rc522_init().
 * @param[in]     password  Its 4 bytes, or NULL for cards with none.
 * @return RC522_ERR_NONE, RC522_ERR_INVALID or RC522_ERR_BUSY.
 */
rc522_err_t rc522_set_password(rc522_t *handle, const uint8_t password[RC522_PASSWORD_SIZE])
{
    rc522_err_t err = RC522_ERR_INVALID;

    assert_param(handle != NULL);

    if (handle->priv.hspi != NULL)
    {
        if (handle->priv.step != (uint8_t)RC522_STEP_IDLE)
        {
            err = RC522_ERR_BUSY;
        }
        else
        {
            if (password != NULL)
            {
                (void)memcpy(handle->priv.password, password, RC522_PASSWORD_SIZE);
            }

            handle->priv.has_password = (password != NULL);
            handle->priv.sector       = RC522_SECTOR_NONE;
            err                       = RC522_ERR_NONE;
        }
    }

    return err;
}

/*****************************************************************************************************/
/**
 * @brief Look once for a card that was not there before. Not from an interrupt.
 *
 * @param[in,out] handle  Handle from rc522_init().
 * @return RC522_ERR_NONE with the card in data, RC522_ERR_NO_CARD, or what went wrong.
 */
rc522_err_t rc522_find(rc522_t *handle)
{
    return rc522_wait(handle, rc522_find_nb(handle));
}

/*****************************************************************************************************/
/**
 * @brief Read from the card's own memory. Not from an interrupt.
 *
 * @param[in,out] handle   Handle from rc522_init(), after a rc522_find().
 * @param[in]     address  The first byte. 0 is the first that is yours.
 * @param[out]    data     Where they go.
 * @param[in]     len      How many, up to the end of data.size.
 * @return RC522_ERR_NONE, or the RC522_ERR_ value that says what went wrong.
 */
rc522_err_t rc522_read(rc522_t *handle, uint16_t address, void *data, uint16_t len)
{
    return rc522_wait(handle, rc522_read_nb(handle, address, data, len));
}

/*****************************************************************************************************/
/**
 * @brief Write to the card's own memory. Not from an interrupt.
 *
 * @param[in,out] handle   Handle from rc522_init(), after a rc522_find().
 * @param[in]     address  The first byte. 0 is the first that is yours.
 * @param[in]     data     The bytes.
 * @param[in]     len      How many, up to the end of data.size.
 * @return RC522_ERR_NONE, or the RC522_ERR_ value that says what went wrong.
 */
rc522_err_t rc522_write(rc522_t *handle, uint16_t address, const void *data, uint16_t len)
{
    return rc522_wait(handle, rc522_write_nb(handle, address, data, len));
}

/*****************************************************************************************************/
/**
 * @brief Read one block by the card's own number for it. Not from an interrupt.
 *
 * @param[in,out] handle  Handle from rc522_init(), after a rc522_find().
 * @param[in]     block   The block of a Classic, or the page of another card.
 * @param[out]    data    Room for 16 bytes. A page fills the first 4.
 * @return RC522_ERR_NONE, or the RC522_ERR_ value that says what went wrong.
 */
rc522_err_t rc522_read_block(rc522_t *handle, uint8_t block, uint8_t data[RC522_BLOCK_SIZE])
{
    return rc522_wait(handle, rc522_read_block_nb(handle, block, data));
}

/*****************************************************************************************************/
/**
 * @brief Write one block by the card's own number for it. Not from an interrupt.
 *
 * @param[in,out] handle  Handle from rc522_init(), after a rc522_find().
 * @param[in]     block   The block of a Classic, or the page of another card.
 * @param[in]     data    16 bytes for a Classic, 4 for a page.
 * @return RC522_ERR_NONE, or the RC522_ERR_ value that says what went wrong.
 */
rc522_err_t rc522_write_block(rc522_t *handle, uint8_t block, const uint8_t *data)
{
    return rc522_wait(handle, rc522_write_block_nb(handle, block, data));
}

/*****************************************************************************************************/
/**
 * @brief rc522_find() as a job. rc522_process() moves it on. Not from an interrupt.
 *
 * @param[in,out] handle  Handle from rc522_init().
 * @return RC522_ERR_NONE once started, or what went wrong.
 */
rc522_err_t rc522_find_nb(rc522_t *handle)
{
    rc522_err_t  err  = RC522_ERR_INVALID;
    rc522_step_t step = RC522_STEP_REQUEST;

    assert_param(handle != NULL);

    if (handle->priv.hspi != NULL)
    {
        /* The card from before first. Halted, it stays quiet for as long as it lies there,
           so each card is found once. */
        if (handle->priv.link == (uint8_t)RC522_LINK_AWAKE)
        {
            step = RC522_STEP_HALT;
        }
        else if (handle->priv.link == (uint8_t)RC522_LINK_LOST)
        {
            step = RC522_STEP_WAKE;
        }
        else
        {
            /* There was none. */
        }

        err = rc522_begin(handle, RC522_JOB_FIND, step);
    }

    return err;
}

/*****************************************************************************************************/
/**
 * @brief rc522_read() as a job. rc522_process() moves it on. Not from an interrupt.
 *
 * @param[in,out] handle   Handle from rc522_init(), after a rc522_find().
 * @param[in]     address  The first byte. 0 is the first that is yours.
 * @param[out]    data     Where they go. It has to stay until the job has ended.
 * @param[in]     len      How many, up to the end of data.size.
 * @return RC522_ERR_NONE once started, or what went wrong.
 */
rc522_err_t rc522_read_nb(rc522_t *handle, uint16_t address, void *data, uint16_t len)
{
    assert_param(handle != NULL);
    assert_param(data != NULL);

    return rc522_access(handle, RC522_JOB_READ, false, address, (uint8_t *)data, NULL, len);
}

/*****************************************************************************************************/
/**
 * @brief rc522_write() as a job. rc522_process() moves it on. Not from an interrupt.
 *
 * @param[in,out] handle   Handle from rc522_init(), after a rc522_find().
 * @param[in]     address  The first byte. 0 is the first that is yours.
 * @param[in]     data     The bytes. They have to stay until the job has ended.
 * @param[in]     len      How many, up to the end of data.size.
 * @return RC522_ERR_NONE once started, or what went wrong.
 */
rc522_err_t rc522_write_nb(rc522_t *handle, uint16_t address, const void *data, uint16_t len)
{
    assert_param(handle != NULL);
    assert_param(data != NULL);

    return rc522_access(handle, RC522_JOB_WRITE, false, address, NULL, (const uint8_t *)data, len);
}

/*****************************************************************************************************/
/**
 * @brief rc522_read_block() as a job. rc522_process() moves it on. Not from an interrupt.
 *
 * @param[in,out] handle  Handle from rc522_init(), after a rc522_find().
 * @param[in]     block   The block of a Classic, or the page of another card.
 * @param[out]    data    Room for 16 bytes, which has to stay until the job has ended.
 * @return RC522_ERR_NONE once started, or what went wrong.
 */
rc522_err_t rc522_read_block_nb(rc522_t *handle, uint8_t block, uint8_t data[RC522_BLOCK_SIZE])
{
    assert_param(handle != NULL);
    assert_param(data != NULL);

    return rc522_access(handle, RC522_JOB_READ, true, block, data, NULL, 0U);
}

/*****************************************************************************************************/
/**
 * @brief rc522_write_block() as a job. rc522_process() moves it on. Not from an interrupt.
 *
 * @param[in,out] handle  Handle from rc522_init(), after a rc522_find().
 * @param[in]     block   The block of a Classic, or the page of another card.
 * @param[in]     data    16 bytes for a Classic, 4 for a page, until the job has ended.
 * @return RC522_ERR_NONE once started, or what went wrong.
 */
rc522_err_t rc522_write_block_nb(rc522_t *handle, uint8_t block, const uint8_t *data)
{
    assert_param(handle != NULL);
    assert_param(data != NULL);

    return rc522_access(handle, RC522_JOB_WRITE, true, block, NULL, data, 0U);
}

/*****************************************************************************************************/
/**
 * @brief Move the job on, and say how it goes. Returns at once. Not from an interrupt.
 *
 * @param[in,out] handle  Handle from rc522_init().
 * @return RC522_ERR_BUSY while a job runs, then how it ended.
 */
rc522_err_t rc522_process(rc522_t *handle)
{
    rc522_err_t    err;
    rc522_answer_t answer = { 0 };
    rc522_step_t   next   = RC522_STEP_IDLE;

    assert_param(handle != NULL);

    if (handle->priv.hspi == NULL)
    {
        err = RC522_ERR_INVALID;
    }
    else if (handle->priv.step == (uint8_t)RC522_STEP_IDLE)
    {
        err = handle->priv.result;
    }
    else
    {
        err = rc522_receive(handle, &answer);

        /* Silence says something too, so it goes on to where the step is known. */
        if ((err == RC522_ERR_NONE) || (err == RC522_ERR_NO_CARD))
        {
            err = rc522_judge(handle, err, &answer, &next);

            if ((err == RC522_ERR_NONE) && (next != RC522_STEP_IDLE))
            {
                err = rc522_start(handle, next);
                if (err == RC522_ERR_NONE)
                {
                    err = RC522_ERR_BUSY;
                }
            }
        }

        if (err != RC522_ERR_BUSY)
        {
            rc522_end(handle, err);
        }
    }

    return err;
}

/*
 * ****************************************************************************************************
 * Private function implementations
 * ****************************************************************************************************
*/

/*****************************************************************************************************/
/**
 * @brief Wait for the job that was started, if it was. Other threads run meanwhile.
 *
 * @param[in,out] handle  Handle from rc522_init().
 * @param[in]     err     What the call that started it returned.
 * @return How it ended.
 */
static rc522_err_t rc522_wait(rc522_t *handle, rc522_err_t err)
{
    rc522_err_t result = err;

    /* A job refused started nothing, so there is nothing to wait for. */
    if (result == RC522_ERR_NONE)
    {
        do
        {
            osal_pause();
            result = rc522_process(handle);
        }
        while (result == RC522_ERR_BUSY);
    }

    return result;
}

/*****************************************************************************************************/
/**
 * @brief Start a read or a write.
 *
 * @param[in,out] handle   The handle.
 * @param[in]     job      RC522_JOB_READ or RC522_JOB_WRITE.
 * @param[in]     raw      true for one block by its number.
 * @param[in]     address  The first byte, or the block.
 * @param[out]    target   Where the bytes go, for a read.
 * @param[in]     source   The bytes, for a write.
 * @param[in]     len      How many. Of a block it is always all.
 * @return RC522_ERR_NONE once started, or what went wrong.
 */
static rc522_err_t rc522_access(rc522_t *handle, rc522_job_t job, bool raw, uint16_t address,
                                uint8_t *target, const uint8_t *source, uint16_t len)
{
    rc522_err_t    err    = RC522_ERR_INVALID;
    rc522_memory_t memory = rc522_memory[handle->data.card];

    /* Runs once. A check that fails breaks out to the one return at the end. */
    do
    {
        if (handle->priv.hspi == NULL)
        {
            break;
        }

        if (handle->priv.step != (uint8_t)RC522_STEP_IDLE)
        {
            err = RC522_ERR_BUSY;
            break;
        }

        if (handle->priv.link == (uint8_t)RC522_LINK_NONE)
        {
            err = RC522_ERR_NO_CARD;
            break;
        }

        if (raw)
        {
            if (address >= memory.blocks)
            {
                break;
            }

            /* A sector whose access bits do not fit together is lost for ever. */
            if ((job == RC522_JOB_WRITE) && rc522_is_classic(handle) &&
                rc522_is_trailer((uint8_t)address) && !rc522_trailer_ok(source))
            {
                break;
            }
        }
        else if ((len == 0U) || (address > memory.size) || (len > (memory.size - address)))
        {
            break;
        }
        else
        {
            /* It is all there. */
        }

        handle->priv.raw     = raw;
        handle->priv.address = address;
        handle->priv.target  = target;
        handle->priv.source  = source;
        handle->priv.len     = raw ? rc522_unit(handle) : len;
        handle->priv.done    = 0U;
        handle->priv.loaded  = false;
        handle->priv.job     = (uint8_t)job;

        err = rc522_begin(handle, job, (handle->priv.link == (uint8_t)RC522_LINK_AWAKE) ?
                                       rc522_next(handle) : RC522_STEP_WAKE);
    }
    while (false);

    return err;
}

/*****************************************************************************************************/
/**
 * @brief Start a job with its first step, unless one runs.
 *
 * @param[in,out] handle  Handle from rc522_init().
 * @param[in]     job     What it is.
 * @param[in]     step    What it begins with.
 * @return RC522_ERR_NONE once started, or what went wrong.
 */
static rc522_err_t rc522_begin(rc522_t *handle, rc522_job_t job, rc522_step_t step)
{
    rc522_err_t err = RC522_ERR_BUSY;

    if (handle->priv.step == (uint8_t)RC522_STEP_IDLE)
    {
        handle->priv.job     = (uint8_t)job;
        handle->priv.refused = false;
        handle->priv.again   = false;

        err = rc522_start(handle, step);
        if (err != RC522_ERR_NONE)
        {
            rc522_end(handle, err);
        }
    }

    return err;
}

/*****************************************************************************************************/
/**
 * @brief End the job.
 *
 * @param[in,out] handle  Handle from rc522_init().
 * @param[in]     result  How it ended.
 */
static void rc522_end(rc522_t *handle, rc522_err_t result)
{
    /* After anything that went wrong a card goes back to sleep, or it did not hear all of
       it. The next read or write calls it again. */
    if ((result != RC522_ERR_NONE) && (handle->priv.link == (uint8_t)RC522_LINK_AWAKE))
    {
        handle->priv.link = (uint8_t)RC522_LINK_LOST;
    }

    handle->priv.result = result;
    handle->priv.step   = (uint8_t)RC522_STEP_IDLE;
}

/*****************************************************************************************************/
/**
 * @brief See what a step has brought, and what comes next.
 *
 * @param[in,out] handle  Handle with a job.
 * @param[in]     err     RC522_ERR_NONE with an answer, or RC522_ERR_NO_CARD after silence.
 * @param[in]     answer  The answer.
 * @param[out]    next    The next step. RC522_STEP_IDLE stays when the job is done.
 * @return RC522_ERR_NONE when all is well, or how the job ended.
 */
static rc522_err_t rc522_judge(rc522_t *handle, rc522_err_t err, const rc522_answer_t *answer,
                               rc522_step_t *next)
{
    rc522_err_t   result = err;
    rc522_piece_t piece  = rc522_piece(handle);

    switch ((rc522_step_t)handle->priv.step)
    {
        case RC522_STEP_HALT:
            /* Silence is a yes. A card that did answer is found once more. */
            handle->priv.link = (uint8_t)RC522_LINK_NONE;
            *next             = RC522_STEP_REQUEST;
            result            = RC522_ERR_NONE;
            break;

        case RC522_STEP_WAKE:
            if (result == RC522_ERR_NONE)
            {
                handle->priv.level = 0U;
                *next              = RC522_STEP_SELECT;
            }
            else if (!handle->priv.again)
            {
                /* A card that was awake takes the first call for an error, and goes to
                   sleep over it. It hears the second. */
                handle->priv.again = true;
                *next              = RC522_STEP_WAKE;
                result             = RC522_ERR_NONE;
            }
            else
            {
                /* It is gone, and no other is there. */
                handle->priv.link = (uint8_t)RC522_LINK_NONE;
            }
            break;

        case RC522_STEP_REQUEST:
            /* Several cards answer at once, and not the same, so what they say is nothing
               to go by. That they do is enough. */
            if (result == RC522_ERR_NONE)
            {
                handle->data.uid_len = 0U;
                handle->priv.level   = 0U;
                handle->priv.known   = 0U;
                *next                = RC522_STEP_NUMBER;
            }
            break;

        case RC522_STEP_NUMBER:
            if (result == RC522_ERR_NONE)
            {
                result = rc522_number(handle, answer, next);
            }
            break;

        case RC522_STEP_SELECT:
            if (result == RC522_ERR_NONE)
            {
                result = rc522_check(answer, 1U);
            }

            if (result == RC522_ERR_NONE)
            {
                result = rc522_selected(handle, answer->data[0], next);
            }
            else if ((result == RC522_ERR_NO_CARD) &&
                     (handle->priv.link != (uint8_t)RC522_LINK_NONE))
            {
                /* It is gone, and another one is there. */
                handle->priv.link = (uint8_t)RC522_LINK_NONE;

                if (handle->priv.job == (uint8_t)RC522_JOB_FIND)
                {
                    *next  = RC522_STEP_REQUEST;
                    result = RC522_ERR_NONE;
                }
            }
            else
            {
                /* It did not go well. */
            }
            break;

        case RC522_STEP_VERSION:
            if (result == RC522_ERR_NONE)
            {
                result = rc522_check(answer, 8U);
            }

            if (result == RC522_ERR_NONE)
            {
                /* An NTAG says so in byte 2, and how large it is in byte 6. */
                if ((answer->data[2] == 0x04U) && (answer->data[6] == 0x0FU))
                {
                    rc522_name(handle, RC522_CARD_NTAG213);
                }
                else if ((answer->data[2] == 0x04U) && (answer->data[6] == 0x11U))
                {
                    rc522_name(handle, RC522_CARD_NTAG215);
                }
                else if ((answer->data[2] == 0x04U) && (answer->data[6] == 0x13U))
                {
                    rc522_name(handle, RC522_CARD_NTAG216);
                }
                else
                {
                    /* Its relatives have the memory of an Ultralight at least. */
                }
            }
            else if (result != RC522_ERR_CARD)
            {
                /* The first Ultralight does not know the question, and falls asleep. */
                handle->priv.link = (uint8_t)RC522_LINK_LOST;
                result            = RC522_ERR_NONE;
            }
            else
            {
                /* Not to be taken for an Ultralight. The card is new for the next look. */
                handle->priv.link = (uint8_t)RC522_LINK_NONE;
            }
            break;

        case RC522_STEP_KEY:
            if ((answer->errors & RC522_ERROR_BITS) != 0U)
            {
                result = RC522_ERR_CARD;
            }
            else if (answer->crypto)
            {
                handle->priv.sector = rc522_sector(piece.block);
                *next               = rc522_next(handle);
            }
            else
            {
                /* A card says nothing to a wrong key, as one that is gone does not. So see
                   if it is there. */
                handle->priv.refused = true;
                *next                = RC522_STEP_WAKE;
                result               = RC522_ERR_NONE;
            }
            break;

        case RC522_STEP_PASSWORD:
            if (result == RC522_ERR_NONE)
            {
                result = rc522_check(answer, 2U);
            }

            if (result == RC522_ERR_NONE)
            {
                handle->priv.sector = 0U;
                *next               = rc522_next(handle);
            }
            else if (result == RC522_ERR_REFUSED)
            {
                result = RC522_ERR_KEY;
            }
            else
            {
                /* It did not go well. */
            }
            break;

        case RC522_STEP_READ:
            if (result == RC522_ERR_NONE)
            {
                result = rc522_check(answer, rc522_is_ntag(handle) ?
                                             (rc522_pages(piece) * RC522_PAGE_SIZE) :
                                             RC522_BLOCK_SIZE);
            }

            if (result == RC522_ERR_NONE)
            {
                if (handle->priv.job == (uint8_t)RC522_JOB_READ)
                {
                    (void)memcpy(&handle->priv.target[handle->priv.done],
                                 &answer->data[piece.offset], piece.len);
                    handle->priv.done += piece.len;
                }
                else
                {
                    /* For a write that is less than a block, the rest of it. */
                    (void)memcpy(handle->priv.block, answer->data, RC522_BLOCK_SIZE);
                    handle->priv.loaded = true;
                }

                *next = rc522_next(handle);
            }
            break;

        case RC522_STEP_ASK:
            if (result == RC522_ERR_NONE)
            {
                result = rc522_check(answer, 0U);
                *next  = RC522_STEP_BLOCK;
            }
            break;

        case RC522_STEP_BLOCK:
        case RC522_STEP_PAGE:
            if (result == RC522_ERR_NONE)
            {
                result = rc522_check(answer, 0U);
            }

            if (result == RC522_ERR_NONE)
            {
                handle->priv.done  += piece.len;
                handle->priv.loaded = false;
                *next               = rc522_next(handle);
            }
            break;

        case RC522_STEP_IDLE:
        default:
            /* No job. */
            break;
    }

    return result;
}

/*****************************************************************************************************/
/**
 * @brief Put together a part of a card's number, bit by bit where several cards answer.
 *
 * @param[in,out] handle  Handle that looks for a card.
 * @param[in]     answer  The bits after those that were known.
 * @param[out]    next    The next step.
 * @return RC522_ERR_NONE, or RC522_ERR_CARD.
 */
static rc522_err_t rc522_number(rc522_t *handle, const rc522_answer_t *answer, rc522_step_t *next)
{
    rc522_err_t err    = RC522_ERR_CARD;
    uint8_t     *part  = handle->priv.part;
    uint8_t     from   = handle->priv.known / 8U;
    uint8_t     room   = (uint8_t)sizeof(handle->priv.part) - from;
    uint8_t     mask   = (uint8_t)((1U << (handle->priv.known % 8U)) - 1U);
    uint8_t     at     = answer->collision & RC522_COLL_POSITION;
    uint8_t     i;

    if (answer->len <= room)
    {
        /* The first byte begins with the bits that were sent. */
        part[from] = (uint8_t)((part[from] & mask) | (answer->data[0] & (uint8_t)~mask));

        for (i = 1U; i < answer->len; i++)
        {
            part[from + i] = answer->data[i];
        }

        if ((answer->errors & RC522_ERROR_COLLISION) == 0U)
        {
            if (((answer->errors & RC522_ERROR_BITS) == 0U) && (answer->len == room) &&
                (answer->bits == 0U) && (part[RC522_PART_SIZE] == rc522_sum(part)))
            {
                *next = RC522_STEP_SELECT;
                err   = RC522_ERR_NONE;
            }
        }
        else if (handle->priv.known > 0U)
        {
            /* Three cards or more. One bit further: where they differ there is a card for
               either. The reader's place of the collision is not used here, as the
               datasheet does not say from where it counts when bits were sent. */
            handle->priv.known++;
            err = RC522_ERR_NONE;
        }
        else if ((answer->collision & RC522_COLL_NONE) == 0U)
        {
            /* All up to there is known, and the bit where they differ as it came. The
               place of bit 32 reads as 0. */
            handle->priv.known = (at == 0U) ? RC522_PART_BITS : at;
            err                = RC522_ERR_NONE;
        }
        else
        {
            /* Two cards with one number. */
        }

        if ((err == RC522_ERR_NONE) && (*next != RC522_STEP_SELECT))
        {
            if (handle->priv.known == RC522_PART_BITS)
            {
                part[RC522_PART_SIZE] = rc522_sum(part);
                *next                 = RC522_STEP_SELECT;
            }
            else
            {
                *next = RC522_STEP_NUMBER;
            }
        }
    }

    return err;
}

/*****************************************************************************************************/
/**
 * @brief Go on after a card was picked by a part of its number.
 *
 * @param[in,out] handle  Handle with a job.
 * @param[in]     sak     What the card said.
 * @param[out]    next    The next step. RC522_STEP_IDLE stays when the job is done.
 * @return RC522_ERR_NONE, RC522_ERR_CARD, or RC522_ERR_KEY for a key refused before.
 */
static rc522_err_t rc522_selected(rc522_t *handle, uint8_t sak, rc522_step_t *next)
{
    rc522_err_t err    = RC522_ERR_NONE;
    bool        is_new = (handle->priv.link == (uint8_t)RC522_LINK_NONE);
    bool        more   = ((sak & RC522_CARD_MORE) != 0U);
    uint8_t     skip   = more ? 1U : 0U;

    if (is_new)
    {
        /* With more to come, the first byte only says so. */
        (void)memcpy(&handle->data.uid[handle->data.uid_len], &handle->priv.part[skip],
                     RC522_PART_SIZE - skip);
        handle->data.uid_len += RC522_PART_SIZE - skip;
    }

    if (more)
    {
        handle->priv.level++;
        handle->priv.known = 0U;

        if (handle->priv.level < RC522_LEVELS)
        {
            *next = is_new ? RC522_STEP_NUMBER : RC522_STEP_SELECT;
        }
        else
        {
            err = RC522_ERR_CARD;
        }
    }
    else
    {
        /* A card that was just picked has nothing open. */
        handle->priv.link   = (uint8_t)RC522_LINK_AWAKE;
        handle->priv.sector = RC522_SECTOR_NONE;

        if (is_new)
        {
            handle->data.sak = sak;

            /* This bit is a Classic's, and what has it but none of these sizes has the
               memory of a 1K at least. */
            if ((sak & 0x08U) != 0U)
            {
                rc522_name(handle, ((sak & 0x11U) == 0x10U) ? RC522_CARD_CLASSIC_4K :
                                   (((sak & 0x11U) == 0x01U) ? RC522_CARD_MINI :
                                                              RC522_CARD_CLASSIC_1K));
            }
            else if (sak == 0U)
            {
                /* An Ultralight, or an NTAG. It has to say which. */
                rc522_name(handle, RC522_CARD_ULTRALIGHT);
                *next = RC522_STEP_VERSION;
            }
            else
            {
                rc522_name(handle, RC522_CARD_OTHER);
            }
        }
        else if (handle->priv.refused)
        {
            /* It is there, so it was the key. */
            err = RC522_ERR_KEY;
        }
        else
        {
            *next = rc522_next(handle);
        }
    }

    return err;
}

/*****************************************************************************************************/
/**
 * @brief What the job has to do with a card that is awake.
 *
 * @param[in] handle  Handle with a job.
 * @return The next step, or RC522_STEP_IDLE when all is done.
 */
static rc522_step_t rc522_next(const rc522_t *handle)
{
    rc522_step_t  step  = RC522_STEP_IDLE;
    rc522_piece_t piece = rc522_piece(handle);

    if (handle->priv.job == (uint8_t)RC522_JOB_FIND)
    {
        /* It is the one from before. */
        step = RC522_STEP_HALT;
    }
    else if (handle->priv.done == handle->priv.len)
    {
        /* Nothing is left. */
    }
    else if (rc522_is_classic(handle) && (handle->priv.sector != rc522_sector(piece.block)))
    {
        step = RC522_STEP_KEY;
    }
    else if (rc522_is_ntag(handle) && handle->priv.has_password && (handle->priv.sector != 0U))
    {
        step = RC522_STEP_PASSWORD;
    }
    else if ((handle->priv.job == (uint8_t)RC522_JOB_READ) ||
             ((piece.len < rc522_unit(handle)) && !handle->priv.loaded))
    {
        step = RC522_STEP_READ;
    }
    else
    {
        step = rc522_is_classic(handle) ? RC522_STEP_ASK : RC522_STEP_PAGE;
    }

    return step;
}

/*****************************************************************************************************/
/**
 * @brief Say what the card is, and with it how much memory it has.
 *
 * @param[in,out] handle  The handle.
 * @param[in]     card    What it is.
 */
static void rc522_name(rc522_t *handle, rc522_card_t card)
{
    handle->data.card = card;
    handle->data.size = rc522_memory[card].size;
}

/*****************************************************************************************************/
/**
 * @brief Check an answer: its bytes and their check bytes, or the 4 bits of a yes or a no.
 *
 * @param[in] answer  The answer.
 * @param[in] len     How many bytes it should have, or 0 for a yes.
 * @return RC522_ERR_NONE, RC522_ERR_REFUSED after a no, or RC522_ERR_CARD.
 */
static rc522_err_t rc522_check(const rc522_answer_t *answer, uint8_t len)
{
    rc522_err_t err  = RC522_ERR_CARD;
    uint8_t     code = answer->data[0] & 0x0FU;

    if ((answer->errors & RC522_ERROR_BITS) != 0U)
    {
        /* Not to be trusted. */
    }
    else if ((answer->len == 1U) && (answer->bits == 4U))
    {
        if (code == RC522_CARD_YES)
        {
            err = (len == 0U) ? RC522_ERR_NONE : RC522_ERR_CARD;
        }
        else if ((code & RC522_CARD_BITS_WRONG) == 0U)
        {
            err = RC522_ERR_REFUSED;
        }
        else
        {
            /* The card says the same of the frame that went out. */
        }
    }
    else if ((len > 0U) && (answer->len == (len + RC522_CRC_SIZE)) && (answer->bits == 0U))
    {
        /* Over the bytes with their check bytes, the sum is 0. */
        err = (rc522_crc(answer->data, answer->len) == 0U) ? RC522_ERR_NONE : RC522_ERR_CARD;
    }
    else
    {
        /* Another length. */
    }

    return err;
}

/*****************************************************************************************************/
/**
 * @brief The block a read or write is at, and what of it is meant.
 *
 * @param[in] handle  Handle with a job.
 * @return The piece.
 */
static rc522_piece_t rc522_piece(const rc522_t *handle)
{
    rc522_piece_t piece = { 0 };
    uint16_t      unit  = rc522_unit(handle);
    uint16_t      at    = handle->priv.address + handle->priv.done;
    uint16_t      left  = handle->priv.len - handle->priv.done;
    uint16_t      room  = unit;
    uint16_t      count;

    if (handle->priv.raw)
    {
        piece.block = (uint8_t)handle->priv.address;
    }
    else
    {
        piece.offset = (uint8_t)(at % unit);
        count        = at / unit;

        if (!rc522_is_classic(handle))
        {
            piece.block = (uint8_t)(RC522_FIRST_PAGE + count);

            /* An NTAG gives several pages at once. An Ultralight does too, but goes on from
               its first page at the end, or where a password begins, and does not say so. */
            if (rc522_is_ntag(handle) && (handle->priv.job == (uint8_t)RC522_JOB_READ))
            {
                room = RC522_BLOCK_SIZE;
            }
        }
        else
        {
            /* Every sector has one block that is not yours, and the first has one more. */
            count++;
            if (count < (RC522_SMALL_SECTORS * (RC522_SMALL_BLOCKS - 1U)))
            {
                piece.block = (uint8_t)(count + (count / (RC522_SMALL_BLOCKS - 1U)));
            }
            else
            {
                count      -= RC522_SMALL_SECTORS * (RC522_SMALL_BLOCKS - 1U);
                piece.block = (uint8_t)(RC522_LARGE_FROM + count +
                                        (count / (RC522_LARGE_BLOCKS - 1U)));
            }
        }
    }

    room     -= piece.offset;
    piece.len = (uint8_t)((left < room) ? left : room);

    return piece;
}

/*****************************************************************************************************/
/**
 * @brief How many pages a piece touches.
 *
 * @param[in] piece  The piece.
 * @return 1 to 4.
 */
static uint8_t rc522_pages(rc522_piece_t piece)
{
    return (uint8_t)((piece.offset + piece.len + RC522_PAGE_SIZE - 1U) / RC522_PAGE_SIZE);
}

/*****************************************************************************************************/
/**
 * @brief Is the card a MIFARE Classic, with blocks of 16 bytes and keys?
 *
 * @param[in] handle  The handle.
 * @return true for one of the three.
 */
static bool rc522_is_classic(const rc522_t *handle)
{
    return (handle->data.card >= RC522_CARD_MINI) && (handle->data.card <= RC522_CARD_CLASSIC_4K);
}

/*****************************************************************************************************/
/**
 * @brief Is the card an NTAG?
 *
 * @param[in] handle  The handle.
 * @return true for one of the three.
 */
static bool rc522_is_ntag(const rc522_t *handle)
{
    return handle->data.card >= RC522_CARD_NTAG213;
}

/*****************************************************************************************************/
/**
 * @brief How many bytes the card writes at once.
 *
 * @param[in] handle  The handle.
 * @return 16, or 4.
 */
static uint8_t rc522_unit(const rc522_t *handle)
{
    return rc522_is_classic(handle) ? RC522_BLOCK_SIZE : RC522_PAGE_SIZE;
}

/*****************************************************************************************************/
/**
 * @brief The sector of a Classic that a block is in.
 *
 * @param[in] block  The block.
 * @return The sector.
 */
static uint8_t rc522_sector(uint8_t block)
{
    return (block < RC522_LARGE_FROM) ?
           (uint8_t)(block / RC522_SMALL_BLOCKS) :
           (uint8_t)(RC522_SMALL_SECTORS + ((block - RC522_LARGE_FROM) / RC522_LARGE_BLOCKS));
}

/*****************************************************************************************************/
/**
 * @brief Is a block of a Classic the one with the keys of its sector?
 *
 * @param[in] block  The block.
 * @return true for the last of a sector.
 */
static bool rc522_is_trailer(uint8_t block)
{
    uint8_t blocks = (block < RC522_LARGE_FROM) ? RC522_SMALL_BLOCKS : RC522_LARGE_BLOCKS;

    return (block % blocks) == (blocks - 1U);
}

/*****************************************************************************************************/
/**
 * @brief Do the access bits in the block with the keys fit together?
 *
 * @param[in] trailer  The 16 bytes of the block.
 * @return true when each of the three groups is there as it is, and inverted.
 */
static bool rc522_trailer_ok(const uint8_t *trailer)
{
    uint8_t first  = trailer[7] >> 4;
    uint8_t second = trailer[8] & 0x0FU;
    uint8_t third  = trailer[8] >> 4;

    return ((first ^ (trailer[6] & 0x0FU)) == 0x0FU) && ((second ^ (trailer[6] >> 4)) == 0x0FU) &&
           ((third ^ (trailer[7] & 0x0FU)) == 0x0FU);
}

/*****************************************************************************************************/
/**
 * @brief The check byte of a part of a number.
 *
 * @param[in] part  Its 4 bytes.
 * @return All of them XORed.
 */
static uint8_t rc522_sum(const uint8_t *part)
{
    return part[0] ^ part[1] ^ part[2] ^ part[3];
}

/*****************************************************************************************************/
/**
 * @brief The check bytes of a frame, CRC_A of ISO 14443-3.
 *
 * @param[in] data  The frame.
 * @param[in] len   Its length.
 * @return The sum, which goes out low byte first.
 */
static uint16_t rc522_crc(const uint8_t *data, uint8_t len)
{
    uint16_t crc = 0x6363U;
    uint8_t  i;
    uint8_t  value;

    for (i = 0U; i < len; i++)
    {
        value  = data[i] ^ (uint8_t)(crc & 0xFFU);
        value ^= (uint8_t)(value << 4);
        crc    = (uint16_t)((crc >> 8) ^ ((uint16_t)value << 8) ^ ((uint16_t)value << 3) ^
                            ((uint16_t)value >> 4));
    }

    return crc;
}

/*****************************************************************************************************/
/**
 * @brief Send what a step has to say to the card.
 *
 * @param[in,out] handle  Handle with a job.
 * @param[in]     step    The step.
 * @return RC522_ERR_NONE once it is on its way, or RC522_ERR_SPI.
 */
static rc522_err_t rc522_start(rc522_t *handle, rc522_step_t step)
{
    rc522_err_t   err                     = RC522_ERR_NONE;
    rc522_piece_t piece                   = rc522_piece(handle);
    uint8_t       frame[RC522_FRAME_SIZE] = { 0 };
    uint8_t       *part                   = handle->priv.part;
    uint8_t       len                     = 0U;
    uint8_t       framing                 = 0U;
    uint8_t       command                 = RC522_COMMAND_TRANSCEIVE;
    uint16_t      wait                    = RC522_WAIT_COMMAND;
    bool          has_crc                 = true;
    uint16_t      crc;
    uint8_t       from;

    switch (step)
    {
        case RC522_STEP_HALT:
            frame[0] = RC522_CARD_HALT;
            len      = 2U;
            wait     = RC522_WAIT_CALL;
            break;

        case RC522_STEP_WAKE:
        case RC522_STEP_REQUEST:
            frame[0] = (step == RC522_STEP_WAKE) ? RC522_CARD_WAKE : RC522_CARD_REQUEST;
            len      = 1U;
            framing  = RC522_SHORT_FRAME;
            wait     = RC522_WAIT_CALL;
            has_crc  = false;

            /* A call goes out in the clear, whatever key was in use. */
            err = rc522_set(handle, RC522_REG_STATUS2, 0U);
            break;

        case RC522_STEP_NUMBER:
            /* The bits that are known, of which there may be a broken byte. The answer goes
               on in the middle of that byte. */
            from     = handle->priv.known % 8U;
            len      = (handle->priv.known + 7U) / 8U;
            frame[0] = RC522_CARD_SELECT + (2U * handle->priv.level);
            frame[1] = (uint8_t)(((2U + (handle->priv.known / 8U)) << 4) | from);
            (void)memcpy(&frame[2], part, len);
            len     += 2U;
            framing  = (uint8_t)((from << 4) | from);
            has_crc  = false;
            break;

        case RC522_STEP_SELECT:
            /* Of a card that is known, the part comes from its number. */
            if (handle->priv.link != (uint8_t)RC522_LINK_NONE)
            {
                from = handle->priv.level * (RC522_PART_SIZE - 1U);
                (void)memcpy(part, &handle->data.uid[from], RC522_PART_SIZE);

                if ((from + RC522_PART_SIZE) < handle->data.uid_len)
                {
                    part[0] = RC522_CARD_PART;
                    (void)memcpy(&part[1], &handle->data.uid[from], RC522_PART_SIZE - 1U);
                }

                part[RC522_PART_SIZE] = rc522_sum(part);
            }

            frame[0] = RC522_CARD_SELECT + (2U * handle->priv.level);
            frame[1] = 0x70U;
            (void)memcpy(&frame[2], part, sizeof(handle->priv.part));
            len = 2U + (uint8_t)sizeof(handle->priv.part);
            break;

        case RC522_STEP_VERSION:
            frame[0] = RC522_CARD_VERSION;
            len      = 1U;
            break;

        case RC522_STEP_KEY:
            /* The reader does this one by itself, with the last 4 bytes of the number. */
            frame[0] = (uint8_t)handle->priv.key_type;
            frame[1] = piece.block;
            (void)memcpy(&frame[2], handle->priv.key, RC522_KEY_SIZE);
            (void)memcpy(&frame[2U + RC522_KEY_SIZE],
                         &handle->data.uid[handle->data.uid_len - RC522_PART_SIZE],
                         RC522_PART_SIZE);
            len     = 2U + RC522_KEY_SIZE + RC522_PART_SIZE;
            command = RC522_COMMAND_AUTHENT;
            has_crc = false;
            break;

        case RC522_STEP_PASSWORD:
            frame[0] = RC522_CARD_PASSWORD;
            (void)memcpy(&frame[1], handle->priv.password, RC522_PASSWORD_SIZE);
            len = 1U + RC522_PASSWORD_SIZE;
            break;

        case RC522_STEP_READ:
            frame[0] = RC522_CARD_READ;
            frame[1] = piece.block;
            len      = 2U;

            if (rc522_is_ntag(handle))
            {
                frame[0] = RC522_CARD_READ_PAGES;
                frame[2] = piece.block + rc522_pages(piece) - 1U;
                len      = 3U;
            }
            break;

        case RC522_STEP_ASK:
            frame[0] = RC522_CARD_WRITE;
            frame[1] = piece.block;
            len      = 2U;
            break;

        case RC522_STEP_BLOCK:
            /* What the card held is there already, when this is less than all of it. */
            (void)memcpy(&handle->priv.block[piece.offset],
                         &handle->priv.source[handle->priv.done], piece.len);
            (void)memcpy(frame, handle->priv.block, RC522_BLOCK_SIZE);
            len = RC522_BLOCK_SIZE;
            break;

        case RC522_STEP_PAGE:
            (void)memcpy(&handle->priv.block[piece.offset],
                         &handle->priv.source[handle->priv.done], piece.len);
            frame[0] = RC522_CARD_WRITE_PAGE;
            frame[1] = piece.block;
            (void)memcpy(&frame[2], handle->priv.block, RC522_PAGE_SIZE);
            len = 2U + RC522_PAGE_SIZE;
            break;

        case RC522_STEP_IDLE:
        default:
            /* Nothing to say. */
            break;
    }

    if (has_crc)
    {
        crc             = rc522_crc(frame, len);
        frame[len]      = (uint8_t)(crc & 0xFFU);
        frame[len + 1U] = (uint8_t)(crc >> 8);
        len            += RC522_CRC_SIZE;
    }

    if (err == RC522_ERR_NONE)
    {
        err = rc522_send(handle, command, frame, len, framing, wait);
    }

    handle->priv.step  = (uint8_t)step;
    handle->priv.start = HAL_GetTick();

    return err;
}

/*****************************************************************************************************/
/**
 * @brief Give the reader a command with a frame, and let it run.
 *
 * @param[in,out] handle   Handle from rc522_init().
 * @param[in]     command  RC522_COMMAND_TRANSCEIVE or RC522_COMMAND_AUTHENT.
 * @param[in]     frame    The frame.
 * @param[in]     len      Its length.
 * @param[in]     framing  The bits of its last byte that count, and above them where in a byte
 *                         the answer begins. 0 for whole bytes.
 * @param[in]     wait     How long the answer may take, in steps of 25 us, less one.
 * @return RC522_ERR_NONE, or RC522_ERR_SPI.
 */
static rc522_err_t rc522_send(rc522_t *handle, uint8_t command, const uint8_t *frame, uint8_t len,
                              uint8_t framing, uint16_t wait)
{
    /* What ran before is stopped, and what it left is cleared. The settings go along each
       time, as a reader whose power failed for a moment has lost them, and says nothing. */
    const uint8_t setup[][2] =
    {
        { RC522_REG_COMMAND, RC522_COMMAND_IDLE },
        { RC522_REG_COM_IRQ, RC522_IRQ_CLEAR },
        { RC522_REG_FIFO_LEVEL, RC522_FIFO_FLUSH },
        { RC522_REG_TX_CONTROL, RC522_TX_CONTROL_ON },
        { RC522_REG_TX_ASK, RC522_TX_ASK_FULL },
        { RC522_REG_TIMER_MODE, RC522_TIMER_MODE_AUTO },
        { RC522_REG_TIMER_SCALE, RC522_TIMER_SCALE_25US },
        { RC522_REG_TIMER_HIGH, (uint8_t)(wait >> 8) },
        { RC522_REG_TIMER_LOW, (uint8_t)(wait & 0xFFU) },
        { RC522_REG_BIT_FRAMING, framing },
    };

    rc522_err_t err = RC522_ERR_NONE;
    uint8_t     i;

    for (i = 0U; (i < (sizeof(setup) / sizeof(setup[0]))) && (err == RC522_ERR_NONE); i++)
    {
        err = rc522_set(handle, setup[i][0], setup[i][1]);
    }

    if (err == RC522_ERR_NONE)
    {
        err = rc522_put(handle, RC522_REG_FIFO_DATA, frame, len);
    }

    if (err == RC522_ERR_NONE)
    {
        err = rc522_set(handle, RC522_REG_COMMAND, command);
    }

    if ((err == RC522_ERR_NONE) && (command == RC522_COMMAND_TRANSCEIVE))
    {
        err = rc522_set(handle, RC522_REG_BIT_FRAMING, RC522_BIT_FRAMING_SEND | framing);
    }

    return err;
}

/*****************************************************************************************************/
/**
 * @brief See if an answer is there.
 *
 * @param[in]  handle  Handle with a step under way.
 * @param[out] answer  The answer.
 * @return RC522_ERR_NONE with an answer, RC522_ERR_NO_CARD after silence, RC522_ERR_BUSY before
 *         either, or what went wrong.
 */
static rc522_err_t rc522_receive(rc522_t *handle, rc522_answer_t *answer)
{
    static const uint8_t irq_reg    = RC522_REG_COM_IRQ;
    static const uint8_t end_regs[] =
    {
        RC522_REG_ERROR, RC522_REG_STATUS2, RC522_REG_FIFO_LEVEL, RC522_REG_CONTROL, RC522_REG_COLL,
    };

    uint8_t     fifo_regs[RC522_FRAME_SIZE];
    uint8_t     end[sizeof(end_regs)] = { 0 };
    uint8_t     irq                   = 0U;
    uint8_t     ended                 = RC522_IRQ_ANSWER;
    uint8_t     len;
    rc522_err_t err;

    /* The time first. A thread held up between the two would else find no answer yet, and
       that it is too late for one. */
    uint32_t elapsed = HAL_GetTick() - handle->priv.start;

    /* With a key the card and the reader talk twice, and the first answer is not the end. */
    if (handle->priv.step == (uint8_t)RC522_STEP_KEY)
    {
        ended = RC522_IRQ_KEY;
    }

    err = rc522_get(handle, &irq_reg, &irq, 1U);

    if (err != RC522_ERR_NONE)
    {
        /* Nothing is known. */
    }
    else if ((irq & ended) != 0U)
    {
        err = rc522_get(handle, end_regs, end, (uint8_t)sizeof(end));

        answer->errors    = end[0];
        answer->crypto    = ((end[1] & RC522_STATUS2_CRYPTO) != 0U);
        answer->len       = end[2] & RC522_FIFO_LEVEL;
        answer->bits      = end[3] & RC522_CONTROL_BITS;
        answer->collision = end[4];

        len = (answer->len < RC522_FRAME_SIZE) ? answer->len : RC522_FRAME_SIZE;

        if ((err == RC522_ERR_NONE) && (len > 0U))
        {
            (void)memset(fifo_regs, (int)RC522_REG_FIFO_DATA, sizeof(fifo_regs));
            err = rc522_get(handle, fifo_regs, answer->data, len);
        }
    }
    else if ((irq & RC522_IRQ_TIMER) != 0U)
    {
        err = RC522_ERR_NO_CARD;
    }
    else
    {
        err = (elapsed > RC522_STEP_MS) ? RC522_ERR_TIMEOUT : RC522_ERR_BUSY;
    }

    return err;
}

/*****************************************************************************************************/
/**
 * @brief Write one register.
 *
 * @param[in] handle  Handle with its SPI and pin.
 * @param[in] reg     The register.
 * @param[in] value   What it gets.
 * @return RC522_ERR_NONE, or RC522_ERR_SPI.
 */
static rc522_err_t rc522_set(const rc522_t *handle, uint8_t reg, uint8_t value)
{
    return rc522_put(handle, reg, &value, 1U);
}

/*****************************************************************************************************/
/**
 * @brief Write bytes to one register, one after the other.
 *
 * @param[in] handle  Handle with its SPI and pin.
 * @param[in] reg     The register.
 * @param[in] data    The bytes.
 * @param[in] len     How many, up to RC522_FRAME_SIZE.
 * @return RC522_ERR_NONE, or RC522_ERR_SPI.
 */
static rc522_err_t rc522_put(const rc522_t *handle, uint8_t reg, const uint8_t *data, uint8_t len)
{
    uint8_t tx[1U + RC522_FRAME_SIZE] = { 0 };
    uint8_t rx[1U + RC522_FRAME_SIZE] = { 0 };

    tx[0] = (uint8_t)(reg << 1);
    (void)memcpy(&tx[1], data, len);

    return rc522_transfer(handle, tx, rx, 1U + (uint16_t)len);
}

/*****************************************************************************************************/
/**
 * @brief Read registers, each by its own address.
 *
 * @param[in]  handle  Handle with its SPI and pin.
 * @param[in]  regs    The registers.
 * @param[out] data    What they hold.
 * @param[in]  len     How many, up to RC522_FRAME_SIZE.
 * @return RC522_ERR_NONE, or RC522_ERR_SPI.
 */
static rc522_err_t rc522_get(const rc522_t *handle, const uint8_t *regs, uint8_t *data,
                             uint8_t len)
{
    uint8_t     tx[1U + RC522_FRAME_SIZE] = { 0 };
    uint8_t     rx[1U + RC522_FRAME_SIZE] = { 0 };
    rc522_err_t err;
    uint8_t     i;

    /* Each address goes out while what the one before it asked for comes in. */
    for (i = 0U; i < len; i++)
    {
        tx[i] = RC522_READ | (uint8_t)(regs[i] << 1);
    }

    err = rc522_transfer(handle, tx, rx, 1U + (uint16_t)len);
    (void)memcpy(data, &rx[1], len);

    return err;
}

/*****************************************************************************************************/
/**
 * @brief Move len bytes each way with the reader selected.
 *
 * @param[in]  handle  Handle with its SPI and pin.
 * @param[in]  tx      The bytes to send.
 * @param[out] rx      The bytes that come back, as many.
 * @param[in]  len     Bytes each way.
 * @return RC522_ERR_NONE, or RC522_ERR_SPI.
 */
static rc522_err_t rc522_transfer(const rc522_t *handle, uint8_t *tx, uint8_t *rx, uint16_t len)
{
    HAL_StatusTypeDef status;

    HAL_GPIO_WritePin(handle->priv.cs_port, handle->priv.cs_pin, GPIO_PIN_RESET);
    status = HAL_SPI_TransmitReceive(handle->priv.hspi, tx, rx, len, RC522_SPI_TIMEOUT_MS);
    HAL_GPIO_WritePin(handle->priv.cs_port, handle->priv.cs_pin, GPIO_PIN_SET);

    return (status == HAL_OK) ? RC522_ERR_NONE : RC522_ERR_SPI;
}
