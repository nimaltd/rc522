/**
 * @file        test_rc522.c
 * @brief       Host unit tests for rc522, over a reader, an SPI and cards the tests make up.
 *
 * @author      Nima Askari (NimaLTD)
 * @website     https://nimaltd.com
 * @email       nima.askari@gmail.com
 * @github      https://www.github.com/nimaltd
 *
 * @copyright   (c) 2026 Nima Askari (NimaLTD)
 *              SPDX-License-Identifier: Apache-2.0
 *              See LICENSE.md in the project root for the full license text.
 *
 * @note        Time is kept in us. The reader answers over SPI as its datasheet has
 *              it: registers, a FIFO, a timer that starts when a frame has gone
 *              out, and interrupt flags that come up when their time has come. The
 *              cards hear its frames bit by bit and answer as ISO 14443-3 and their
 *              own datasheets have it: they sleep after a halt and after anything
 *              they do not like, several of them answer over each other, a Classic
 *              keeps silent to a wrong key, and an NTAG refuses what a password
 *              covers. The model counts what breaks a rule, such as a frame with
 *              wrong check bytes or a byte read from an empty FIFO, and tearDown()
 *              fails the test for it. Every test runs twice: osal_pause() sleeps to
 *              the next ms, as with an RTOS, and does nothing, as bare metal.
 */

/*
 * ****************************************************************************************************
 * Includes
 * ****************************************************************************************************
*/

#include <setjmp.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "osal.h"
#include "rc522.h"
#include "unity.h"

/*
 * ****************************************************************************************************
 * Macros
 * ****************************************************************************************************
*/

#define MS              1000U
#define NEVER           UINT64_MAX
#define CARDS           6U
#define NULL_CALLS      16

/* A bit on the air takes 128 clocks of 13.56 MHz, 9.44 us, and a card starts to answer
   86 us after the last one. */
#define BITS_US(bits)   (((uint64_t)(bits) * 944U) / 100U)
#define ANSWER_US       86U

/* The longest the datasheets give: a read, a write, a check of the key. */
#define READ_US         4900U
#define WRITE_US        9900U
#define KEY_US          900U

/* What a card needs with the field on, and without it to forget all. */
#define FIELD_US        5000U

/*
 * ****************************************************************************************************
 * Types
 * ****************************************************************************************************
*/

/*****************************************************************************************************/
/**
 * @brief Where a card is, by ISO 14443-3.
 */
typedef enum
{
    CARD_IDLE   = 0, /**< Hears a request.                     */
    CARD_HALT   = 1, /**< Hears a wake up only.                */
    CARD_READY  = 2, /**< Its number is being asked for.       */
    CARD_ACTIVE = 3, /**< It was picked, and takes commands.   */

} card_state_t;

/*****************************************************************************************************/
/**
 * @brief A card.
 */
typedef struct
{
    bool         present;        /**< It lies on the reader.                            */
    uint64_t     since;          /**< When it came into the field, or the field to it.  */
    rc522_card_t kind;           /**< What it is.                                       */
    uint8_t      uid[10];        /**< Its number.                                       */
    uint8_t      uid_len;        /**< 4, 7 or 10.                                       */
    uint8_t      sak;            /**< Its last SAK.                                     */
    uint8_t      version[8];     /**< Its answer to GET_VERSION. All 0 for none.        */
    uint16_t     blocks;         /**< Blocks or pages it has.                           */
    uint8_t      unit;           /**< Bytes in each.                                    */
    uint8_t      memory[256][16]; /**< All of it, with the keys.                        */
    card_state_t state;          /**< Where it is.                                      */
    bool         was_halted;     /**< It sleeps in HALT, and not in IDLE.               */
    uint8_t      level;          /**< The part of the number it is at.                  */
    int          sector;         /**< The sector of a Classic that is open, or -1.      */
    int          writing;        /**< The block whose bytes are to follow, or -1.       */
    int          no_read;        /**< A block that may not be read, or -1.              */
    int          no_write;       /**< A block that may not be written, or -1.           */
    bool         endless;        /**< Its number never ends, as no real one's does.     */
    int          locked_from;    /**< The first page behind the password.               */
    bool         locked_reads;   /**< Reading them needs it too.                        */
    uint8_t      password[4];    /**< The password.                                     */
    bool         unlocked;       /**< It was given.                                     */
    uint32_t     wrong;          /**< Wrong keys and passwords it got.                  */
    uint32_t     opened;         /**< Sectors that were opened.                         */

} card_t;

/*****************************************************************************************************/
/**
 * @brief What goes over the air one way.
 */
typedef struct
{
    uint8_t  data[20]; /**< The bits, the lowest of each byte first.                 */
    uint16_t bits;     /**< How many.                                                */
    uint32_t delay;    /**< How long the card took for it.                           */

} air_t;

/*****************************************************************************************************/
/**
 * @brief The reader at the other end of the SPI.
 */
typedef struct
{
    bool     present;      /**< Answers at all. Without it every byte reads line.     */
    uint8_t  line;         /**< What the data line reads with no reader on it.        */
    uint8_t  version;      /**< Its version.                                          */
    uint32_t start_us;     /**< How long it takes to start after a reset.             */
    uint64_t ready;        /**< When it has started.                                  */
    bool     stuck;        /**< No command ever ends.                                 */
    bool     ends_wrong;   /**< A wrong key ends the command, as on some copies.      */
    bool     selected;     /**< Chip select is low.                                   */
    uint8_t  reg[64];      /**< Its registers.                                        */
    uint8_t  fifo[64];     /**< Its FIFO.                                             */
    uint8_t  fifo_len;     /**< How many bytes are in it.                             */
    uint64_t field_on;     /**< When the field went on, or NEVER.                     */
    uint64_t field_off;    /**< When it went off.                                     */
    uint64_t half_at;      /**< When the first of two answers has come, or NEVER.     */
    uint64_t end_at;       /**< When the answer has come, or NEVER.                   */
    uint64_t timer_at;     /**< When the timer ends, or NEVER.                        */
    air_t    answer;       /**< The answer on its way.                                */
    uint8_t  align;        /**< The bit of the first byte it goes to.                 */
    uint8_t  errors;       /**< The errors that come with it.                         */
    uint8_t  collision;    /**< Where it broke, for the collision register.           */
    bool     opens;        /**< It is a key's, and was right.                         */

} reader_t;

/*
 * ****************************************************************************************************
 * Global variables
 * ****************************************************************************************************
*/

static rc522_t           reader;
static SPI_HandleTypeDef hspi;
static GPIO_TypeDef      port;
static reader_t          chip;
static card_t            cards[CARDS];

static uint64_t now;
static bool     rtos;
static uint32_t pauses;
static uint32_t transfers;
static uint32_t fail_transfer;

static uint32_t exchanges;
static uint32_t flip_answer;
static int      flip_bit;
static uint32_t cut_answer;
static uint8_t  cut_bits;
static uint32_t error_answer;
static bool     spoiled;
static uint32_t leave_at;
static bool     counts_from_bit;
static uint32_t noise;

static uint32_t    breaks;
static const char  *broke;

static uint32_t asserts;
static bool     assert_expected;
static jmp_buf  assert_jump;

/*
 * ****************************************************************************************************
 * The cards
 * ****************************************************************************************************
*/

/*****************************************************************************************************/
/**
 * @brief Remember that the library broke a rule.
 */
static void rule(bool kept, const char *what)
{
    if (!kept)
    {
        breaks++;
        broke = what;
    }
}

/*****************************************************************************************************/
/**
 * @brief The next of a row of numbers that look like chance, the same in every run.
 */
static uint32_t chance(void)
{
    noise = (noise * 1103515245U) + 12345U;

    return (noise >> 16) & 0x7FFFU;
}

/*****************************************************************************************************/
/**
 * @brief CRC_A bit by bit, as ISO 14443-3 writes it down.
 */
static uint16_t crc_a(const uint8_t *data, uint16_t len)
{
    uint16_t crc = 0x6363U;
    uint16_t i;
    uint8_t  bit;

    for (i = 0U; i < len; i++)
    {
        crc ^= data[i];
        for (bit = 0U; bit < 8U; bit++)
        {
            crc = (uint16_t)(((crc & 1U) != 0U) ? ((crc >> 1) ^ 0x8408U) : (crc >> 1));
        }
    }

    return crc;
}

/*****************************************************************************************************/
/**
 * @brief Answer with bytes and their check bytes.
 */
static void say(air_t *out, const uint8_t *data, uint8_t len, uint32_t delay)
{
    uint16_t crc = crc_a(data, len);

    memcpy(out->data, data, len);
    out->data[len]      = (uint8_t)crc;
    out->data[len + 1U] = (uint8_t)(crc >> 8);
    out->bits           = (uint16_t)((len + 2U) * 8U);
    out->delay          = delay;
}

/*****************************************************************************************************/
/**
 * @brief Answer with 4 bits.
 */
static void say_code(air_t *out, uint8_t code, uint32_t delay)
{
    out->data[0] = code;
    out->bits    = 4U;
    out->delay   = delay;
}

/*****************************************************************************************************/
/**
 * @brief Go to sleep, over an error or an unknown command.
 */
static void fall_asleep(card_t *card)
{
    card->state    = card->was_halted ? CARD_HALT : CARD_IDLE;
    card->sector   = -1;
    card->writing  = -1;
    card->unlocked = false;
}

/*****************************************************************************************************/
/**
 * @brief Refuse, and go to sleep over it.
 */
static void refuse(card_t *card, air_t *out, uint8_t code)
{
    fall_asleep(card);
    say_code(out, code, ANSWER_US);
}

/*****************************************************************************************************/
/**
 * @brief The sector of a block, and the block with its keys.
 */
static int sector_of(int block, int *trailer)
{
    int sector = 0;
    int last   = 3;

    while (block > last)
    {
        sector++;
        last += (sector < 32) ? 4 : 16;
    }

    if (trailer != NULL)
    {
        *trailer = last;
    }

    return sector;
}

/*****************************************************************************************************/
/**
 * @brief The 5 bytes of a part of a card's number, and whether more are to come.
 */
static bool part_of(const card_t *card, uint8_t level, uint8_t part[5])
{
    uint8_t from = (uint8_t)(level * 3U);
    bool    more = card->endless || (card->uid_len > (uint8_t)(from + 4U));

    if (card->endless)
    {
        memset(part, 0x88, 4U);
    }
    else if (more)
    {
        part[0] = 0x88U;
        memcpy(&part[1], &card->uid[from], 3U);
    }
    else
    {
        memcpy(part, &card->uid[from], 4U);
    }

    part[4] = part[0] ^ part[1] ^ part[2] ^ part[3];

    return more;
}

/*****************************************************************************************************/
/**
 * @brief Hear a frame while the number is being asked for.
 */
static void card_ready(card_t *card, const uint8_t *frame, uint8_t len, uint8_t last, air_t *out)
{
    uint8_t part[5];
    bool    more  = part_of(card, card->level, part);
    uint8_t given = (uint8_t)((((frame[1] >> 4) - 2U) * 8U) + (frame[1] & 0x07U));
    uint8_t i;
    uint8_t sak;
    bool    match = true;

    if ((len < 2U) || (frame[0] != (0x93U + (2U * card->level))))
    {
        fall_asleep(card);
    }
    else if (frame[1] == 0x70U)
    {
        rule((len == 9U) && (last == 0U) && (crc_a(frame, 9U) == 0U), "a select of the wrong form");

        if (memcmp(&frame[2], part, 5U) != 0)
        {
            fall_asleep(card);
        }
        else
        {
            sak = more ? 0x04U : card->sak;
            say(out, &sak, 1U, ANSWER_US);
            if (more)
            {
                card->level++;
            }
            else
            {
                card->state = CARD_ACTIVE;
            }
        }
    }
    else
    {
        rule((given < 40U) && (last == (frame[1] & 0x07U)) &&
             (len == (2U + ((given + 7U) / 8U))), "an anticollision frame of the wrong form");

        for (i = 0U; i < given; i++)
        {
            match = match && ((((frame[2U + (i / 8U)] ^ part[i / 8U]) >> (i % 8U)) & 1U) == 0U);
        }

        /* One that does not match keeps quiet, and stays. */
        if (match)
        {
            for (i = given; i < 40U; i++)
            {
                if (((part[i / 8U] >> (i % 8U)) & 1U) != 0U)
                {
                    out->data[(i - given) / 8U] |= (uint8_t)(1U << ((i - given) % 8U));
                }
            }
            out->bits  = (uint16_t)(40U - given);
            out->delay = ANSWER_US;
        }
    }
}

/*****************************************************************************************************/
/**
 * @brief Is a page of an NTAG behind its password for this?
 */
static bool page_locked(const card_t *card, int page, bool writes)
{
    return !card->unlocked && (page >= card->locked_from) && (writes || card->locked_reads);
}

/*****************************************************************************************************/
/**
 * @brief Hear a command, picked.
 */
static void card_command(card_t *card, const uint8_t *frame, uint8_t len, air_t *out)
{
    static const uint8_t pack[2] = { 0x12U, 0x34U };

    bool    classic   = (card->unit == 16U);
    bool    ntag      = (card->kind >= RC522_CARD_NTAG213);
    int     block     = frame[1];
    int     trailer   = 0;
    uint8_t bytes[18] = { 0 };
    int     i;

    if (card->writing >= 0)
    {
        rule(len == 18U, "a block of the wrong length");
        memcpy(card->memory[card->writing], frame, 16U);
        card->writing = -1;
        say_code(out, 0x0AU, WRITE_US);
    }
    else if ((frame[0] == 0x50U) && (len == 4U))
    {
        fall_asleep(card);
        card->state      = CARD_HALT;
        card->was_halted = true;
    }
    else if (card->kind == RC522_CARD_OTHER)
    {
        fall_asleep(card);
    }
    else if ((frame[0] == 0x30U) && (len == 4U))
    {
        if ((block >= card->blocks) || (block == card->no_read) || page_locked(card, block, false) ||
            (classic && (sector_of(block, &trailer) != card->sector)))
        {
            refuse(card, out, classic ? 0x04U : 0x00U);
        }
        else
        {
            if (classic)
            {
                memcpy(bytes, card->memory[block], 16U);
                if (block == trailer)
                {
                    memset(bytes, 0, 6U);
                }
            }
            else
            {
                /* Four pages, and from the first on after the last. */
                for (i = 0; i < 4; i++)
                {
                    memcpy(&bytes[4 * i], card->memory[(block + i) % card->blocks], 4U);
                }
            }
            say(out, bytes, 16U, READ_US);
        }
    }
    else if (ntag && (frame[0] == 0x3AU) && (len == 5U))
    {
        rule((frame[2] >= block) && ((frame[2] - block) < 4), "too many pages for a frame");

        if ((frame[2] >= card->blocks) || page_locked(card, frame[2], false) ||
            ((card->no_read >= block) && (card->no_read <= frame[2])))
        {
            refuse(card, out, 0x00U);
        }
        else
        {
            for (i = block; i <= frame[2]; i++)
            {
                memcpy(&bytes[4 * (i - block)], card->memory[i], 4U);
            }
            say(out, bytes, (uint8_t)(4 * (i - block)), READ_US);
        }
    }
    else if (classic && (frame[0] == 0xA0U) && (len == 4U))
    {
        if ((block >= card->blocks) || (block == card->no_write) || (block == 0) ||
            (sector_of(block, NULL) != card->sector))
        {
            refuse(card, out, 0x04U);
        }
        else
        {
            card->writing = block;
            say_code(out, 0x0AU, ANSWER_US);
        }
    }
    else if (!classic && (frame[0] == 0xA2U) && (len == 8U))
    {
        if ((block < 2) || (block >= card->blocks) || (block == card->no_write) ||
            page_locked(card, block, true))
        {
            refuse(card, out, 0x00U);
        }
        else
        {
            memcpy(card->memory[block], &frame[2], 4U);
            say_code(out, 0x0AU, WRITE_US);
        }
    }
    else if (ntag && (frame[0] == 0x60U) && (len == 3U))
    {
        say(out, card->version, 8U, READ_US);
    }
    else if (ntag && (frame[0] == 0x1BU) && (len == 7U))
    {
        if (memcmp(&frame[1], card->password, 4U) == 0)
        {
            card->unlocked = true;
            say(out, pack, 2U, READ_US);
        }
        else
        {
            card->wrong++;
            refuse(card, out, 0x04U);
        }
    }
    else if (card->version[1] != 0U)
    {
        /* One that knows GET_VERSION, and says no to the rest. */
        if ((frame[0] == 0x60U) && (len == 3U))
        {
            say(out, card->version, 8U, READ_US);
        }
        else
        {
            refuse(card, out, 0x00U);
        }
    }
    else
    {
        /* The first Ultralight says nothing at all. */
        rule(frame[0] == 0x60U, "a command the card does not have");
        fall_asleep(card);
    }
}

/*****************************************************************************************************/
/**
 * @brief Hear a frame, and answer or not.
 */
static void card_hear(card_t *card, const uint8_t *frame, uint8_t len, uint8_t last, bool crypto,
                      air_t *out)
{
    static const uint8_t atqa[2] = { 0x44U, 0x00U };

    bool called = (len == 1U) && (last == 7U) && !crypto &&
                  ((frame[0] == 0x52U) || ((frame[0] == 0x26U) && (card->state != CARD_HALT)));

    if ((card->state == CARD_IDLE) || (card->state == CARD_HALT))
    {
        if (called)
        {
            card->was_halted = (card->state == CARD_HALT);
            card->state      = CARD_READY;
            card->level      = 0U;
            memcpy(out->data, atqa, sizeof(atqa));
            out->data[0] = (uint8_t)(card->uid_len * 8U);
            out->bits    = 16U;
            out->delay   = ANSWER_US;
        }
    }
    else if ((len == 1U) && (last == 7U))
    {
        /* Awake already: an error to it. */
        fall_asleep(card);
    }
    else if (card->state == CARD_READY)
    {
        card_ready(card, frame, len, last, out);
    }
    else if (crypto != (card->sector >= 0))
    {
        /* One of the two encrypts, so it hears nothing it knows. */
        fall_asleep(card);
    }
    else
    {
        rule((len > 2U) && (last == 0U) && (crc_a(frame, len) == 0U), "wrong check bytes");
        card_command(card, frame, len, out);
    }
}

/*
 * ****************************************************************************************************
 * The reader
 * ****************************************************************************************************
*/

/*****************************************************************************************************/
/**
 * @brief The field goes off, or on again.
 */
static void chip_field(bool on)
{
    uint8_t i;

    if (on && (chip.field_on == NEVER))
    {
        chip.field_on = now;
        for (i = 0U; i < CARDS; i++)
        {
            /* Without the field for long enough they have forgotten all. */
            if ((now - chip.field_off) >= FIELD_US)
            {
                cards[i].was_halted = false;
                fall_asleep(&cards[i]);
            }
            cards[i].since = now;
        }
    }
    else if (!on && (chip.field_on != NEVER))
    {
        chip.field_on  = NEVER;
        chip.field_off = now;
    }
    else
    {
        /* As it was. */
    }
}

/*****************************************************************************************************/
/**
 * @brief Come up as after a reset.
 */
static void chip_reset(void)
{
    memset(chip.reg, 0, sizeof(chip.reg));
    chip.reg[0x01] = 0x20U;
    chip.reg[0x04] = 0x14U;
    chip.reg[0x0E] = 0xA0U;
    chip.reg[0x14] = 0x80U;
    chip.reg[0x37] = chip.version;
    chip.fifo_len  = 0U;
    chip.half_at   = NEVER;
    chip.end_at    = NEVER;
    chip.timer_at  = NEVER;
    chip_field(false);
}

/*****************************************************************************************************/
/**
 * @brief Can this card hear the reader now?
 */
static bool in_field(const card_t *card)
{
    return card->present && (chip.field_on != NEVER) && ((now - card->since) >= FIELD_US) &&
           (chip.reg[0x15] == 0x40U);
}

/*****************************************************************************************************/
/**
 * @brief How long the timer runs, in us, or NEVER when it does not start by itself.
 */
static uint64_t chip_timer(void)
{
    uint64_t scale  = ((uint64_t)(chip.reg[0x2A] & 0x0FU) << 8) | chip.reg[0x2B];
    uint64_t reload = ((uint64_t)chip.reg[0x2C] << 8) | chip.reg[0x2D];

    return ((chip.reg[0x2A] & 0x80U) != 0U) ?
           (((reload + 1U) * ((2U * scale) + 1U) * 100U) / 1356U) : NEVER;
}

/*****************************************************************************************************/
/**
 * @brief Count an exchange, and take the cards away if this is the one.
 */
static void chip_exchange(void)
{
    uint8_t i;

    exchanges++;

    if (exchanges == leave_at)
    {
        for (i = 0U; i < CARDS; i++)
        {
            cards[i].present = false;
        }
    }
}

/*****************************************************************************************************/
/**
 * @brief Send what is in the FIFO, and work out what comes back and when.
 */
static void chip_send(void)
{
    uint8_t  last     = chip.reg[0x0D] & 0x07U;
    bool     crypto   = (chip.reg[0x08] & 0x08U) != 0U;
    uint64_t sent     = now + BITS_US((chip.fifo_len * 9U) + 2U);
    uint64_t timer    = chip_timer();
    uint32_t speaking = 0U;
    uint16_t broken   = 0U;
    air_t    said;
    uint8_t  i;
    uint16_t bit;

    chip_exchange();
    memset(&chip.answer, 0, sizeof(chip.answer));
    chip.align     = (chip.reg[0x0D] >> 4) & 0x07U;
    chip.errors    = 0U;
    chip.collision = 0x20U;
    chip.opens     = false;

    rule(chip.fifo_len > 0U, "nothing to send");

    for (i = 0U; i < CARDS; i++)
    {
        memset(&said, 0, sizeof(said));

        if (in_field(&cards[i]))
        {
            card_hear(&cards[i], chip.fifo, chip.fifo_len, last, crypto, &said);
        }

        if (said.bits != 0U)
        {
            if (speaking == 0U)
            {
                chip.answer = said;
            }
            else
            {
                /* The reader sees both at once, and knows the first bit that is not the same.
                   What follows it is worth nothing. */
                for (bit = 0U; (bit < said.bits) && (broken == 0U); bit++)
                {
                    if ((((said.data[bit / 8U] ^ chip.answer.data[bit / 8U]) >> (bit % 8U)) & 1U) !=
                        0U)
                    {
                        broken = bit + 1U;
                    }
                }
            }
            speaking++;
        }
    }

    /* The first two may agree up to a bit where the third does not. */
    if (broken != 0U)
    {
        for (i = 0U; i < CARDS; i++)
        {
            uint8_t part[5];

            if (cards[i].present && (cards[i].state == CARD_READY) && (chip.answer.bits != 16U))
            {
                uint8_t given = (uint8_t)(40U - chip.answer.bits);

                (void)part_of(&cards[i], cards[i].level, part);
                for (bit = 0U; bit < (broken - 1U); bit++)
                {
                    uint8_t at = (uint8_t)(given + bit);

                    if ((((part[at / 8U] >> (at % 8U)) ^ (chip.answer.data[bit / 8U] >> (bit % 8U))) &
                         1U) != 0U)
                    {
                        /* Only one that has all of the given bits spoke. */
                        uint8_t k;
                        bool    spoke = true;

                        for (k = 0U; k < given; k++)
                        {
                            spoke = spoke && ((((chip.fifo[2U + (k / 8U)] ^ part[k / 8U]) >>
                                                (k % 8U)) & 1U) == 0U);
                        }
                        if (spoke)
                        {
                            broken = bit + 1U;
                        }
                    }
                }
            }
        }

        for (bit = broken - 1U; bit < chip.answer.bits; bit++)
        {
            chip.answer.data[bit / 8U] &= (uint8_t)~(1U << (bit % 8U));
            chip.answer.data[bit / 8U] |= (uint8_t)((chance() & 1U) << (bit % 8U));
        }

        chip.errors = (uint8_t)(0x08U | ((chance() & 1U) << 1));

        /* From where it counts when bits were sent, the datasheet does not say. */
        if (!counts_from_bit)
        {
            broken += chip.align;
        }
        chip.collision = (broken > 32U) ? 0x20U : (uint8_t)(broken & 0x1FU);
    }

    if ((chip.answer.bits != 0U) && (exchanges == flip_answer))
    {
        bit = (uint16_t)(((flip_bit < 0) ? chance() : (uint32_t)flip_bit) % chip.answer.bits);
        chip.answer.data[bit / 8U] ^= (uint8_t)(1U << (bit % 8U));
        spoiled = true;
    }

    if ((chip.answer.bits != 0U) && (exchanges == cut_answer))
    {
        spoiled          = (chip.answer.bits != cut_bits);
        chip.answer.bits = cut_bits;
    }

    if ((chip.answer.bits != 0U) && (exchanges == error_answer))
    {
        chip.errors |= 0x02U;
        spoiled      = true;
    }

    chip.fifo_len = 0U;
    chip.half_at  = NEVER;
    chip.end_at   = NEVER;
    chip.timer_at = NEVER;

    if (!chip.stuck)
    {
        if ((chip.answer.bits != 0U) && ((timer == NEVER) || (chip.answer.delay < timer)))
        {
            chip.end_at = sent + chip.answer.delay + BITS_US((chip.answer.bits * 9U) / 8U);
        }
        else if (timer != NEVER)
        {
            chip.timer_at = sent + timer;
        }
        else
        {
            /* It never ends. */
        }
    }
}

/*****************************************************************************************************/
/**
 * @brief Open a sector with the key in the FIFO.
 */
static void chip_authent(void)
{
    bool     crypto = (chip.reg[0x08] & 0x08U) != 0U;
    uint64_t sent   = now + BITS_US(38U);
    uint64_t timer  = chip_timer();
    uint8_t  i;
    int      trailer;
    int      sector;

    chip_exchange();
    rule(chip.fifo_len == 12U, "a key of the wrong length");
    rule((chip.fifo[0] == 0x60U) || (chip.fifo[0] == 0x61U), "a key that is neither A nor B");

    memset(&chip.answer, 0, sizeof(chip.answer));
    chip.errors    = 0U;
    chip.collision = 0x20U;
    chip.opens     = false;
    chip.half_at   = NEVER;
    chip.end_at    = NEVER;
    chip.timer_at  = NEVER;

    if (chip.stuck)
    {
        chip.fifo_len = 0U;
        return;
    }

    chip.timer_at = sent + timer;

    for (i = 0U; i < CARDS; i++)
    {
        card_t *card = &cards[i];

        if (!in_field(card) || (card->state != CARD_ACTIVE))
        {
            continue;
        }

        rule(card->unit == 16U, "a key for a card that has none");
        rule(memcmp(&chip.fifo[8], &card->uid[card->uid_len - 4U], 4U) == 0, "another card's number");

        if (crypto != (card->sector >= 0))
        {
            fall_asleep(card);
            continue;
        }

        sector        = sector_of(chip.fifo[1], &trailer);
        chip.half_at  = sent + ANSWER_US + BITS_US(36U);
        chip.timer_at = chip.half_at + BITS_US(72U) + timer;

        if (memcmp(&chip.fifo[2], &card->memory[trailer][(chip.fifo[0] == 0x60U) ? 0 : 10], 6U) == 0)
        {
            card->sector = sector;
            card->opened++;
            chip.opens    = true;
            chip.end_at   = chip.half_at + BITS_US(72U) + KEY_US;
            chip.timer_at = NEVER;

            if (exchanges == error_answer)
            {
                chip.errors = 0x01U;
                chip.opens  = false;
                spoiled     = true;
            }
        }
        else
        {
            card->wrong++;
            fall_asleep(card);

            if (chip.ends_wrong)
            {
                chip.end_at   = chip.timer_at;
                chip.timer_at = NEVER;
            }
        }
    }

    chip.fifo_len = 0U;
}

/*****************************************************************************************************/
/**
 * @brief Let what was to come by now come.
 */
static void chip_run(void)
{
    uint16_t bit;
    uint16_t to;

    if ((chip.reg[0x01] == 0x10U) && (now >= chip.ready))
    {
        chip.reg[0x01] = 0x20U;
    }

    if (now >= chip.half_at)
    {
        chip.half_at = NEVER;
        chip.reg[0x04] |= 0x20U;
    }

    if (now >= chip.timer_at)
    {
        chip.timer_at = NEVER;
        chip.reg[0x04] |= 0x01U;
    }

    if (now >= chip.end_at)
    {
        chip.end_at = NEVER;
        chip.reg[0x04] |= ((chip.reg[0x01] & 0x0FU) == 0x0EU) ? 0x10U : 0x20U;
        chip.reg[0x04] |= (chip.errors != 0U) ? 0x02U : 0x00U;
        chip.reg[0x06]  = chip.errors;
        chip.reg[0x0E]  = 0x80U | chip.collision;

        if ((chip.reg[0x01] & 0x0FU) == 0x0EU)
        {
            chip.reg[0x01] = 0U;
        }

        if (chip.opens)
        {
            chip.reg[0x08] |= 0x08U;
        }

        memset(chip.fifo, 0, sizeof(chip.fifo));
        for (bit = 0U; bit < chip.answer.bits; bit++)
        {
            to = bit + chip.align;
            if (((chip.answer.data[bit / 8U] >> (bit % 8U)) & 1U) != 0U)
            {
                chip.fifo[to / 8U] |= (uint8_t)(1U << (to % 8U));
            }
        }
        to             = (chip.answer.bits != 0U) ? (uint16_t)(chip.answer.bits + chip.align) : 0U;
        chip.fifo_len  = (uint8_t)((to + 7U) / 8U);
        chip.reg[0x0C] = (uint8_t)(to % 8U);
    }
}

/*****************************************************************************************************/
/**
 * @brief Take a byte for a register.
 */
static void chip_write(uint8_t address, uint8_t value)
{
    switch (address)
    {
        case 0x01U:
            if (value == 0x0FU)
            {
                chip_reset();
                chip.reg[0x01] = 0x10U;
                chip.ready     = now + chip.start_us;
            }
            else
            {
                rule(chip.end_at == NEVER, "cut an answer short");
                rule((value == 0U) || ((chip.reg[0x01] & 0x0FU) == 0U), "a command over another");
                chip.reg[0x01] = value;
                chip.half_at   = NEVER;
                chip.end_at    = NEVER;
                chip.timer_at  = NEVER;
                if (value == 0x0EU)
                {
                    chip.reg[0x06] = 0U;
                    chip.reg[0x0C] = 0U;
                    chip_authent();
                }
            }
            break;

        case 0x04U:
            rule((value & 0x80U) == 0U, "set flags in place of clearing them");
            chip.reg[0x04] &= (uint8_t)~value;
            break;

        case 0x09U:
            rule(chip.fifo_len < 64U, "too much for the FIFO");
            chip.fifo[chip.fifo_len] = value;
            chip.fifo_len++;
            break;

        case 0x0AU:
            if ((value & 0x80U) != 0U)
            {
                chip.fifo_len = 0U;
            }
            break;

        case 0x0DU:
            chip.reg[0x0D] = value;
            if ((value & 0x80U) != 0U)
            {
                rule(chip.reg[0x01] == 0x0CU, "sent without the command for it");
                chip.reg[0x06] = 0U;
                chip.reg[0x0C] = 0U;
                chip_send();
            }
            break;

        case 0x14U:
            chip.reg[0x14] = value;
            chip_field((value & 0x83U) == 0x83U);
            break;

        case 0x08U:
        case 0x15U:
        case 0x2AU:
        case 0x2BU:
        case 0x2CU:
        case 0x2DU:
            chip.reg[address] = value;
            break;

        default:
            rule(false, "wrote a register it has no business with");
            break;
    }
}

/*****************************************************************************************************/
/**
 * @brief Give the byte of a register.
 */
static uint8_t chip_read(uint8_t address)
{
    uint8_t value = chip.reg[address];
    uint8_t i;

    if (address == 0x09U)
    {
        rule(chip.fifo_len > 0U, "read an empty FIFO");
        value = chip.fifo[0];
        for (i = 1U; i < chip.fifo_len; i++)
        {
            chip.fifo[i - 1U] = chip.fifo[i];
        }
        chip.fifo_len -= (chip.fifo_len > 0U) ? 1U : 0U;
    }
    else if (address == 0x0AU)
    {
        value = chip.fifo_len;
    }
    else
    {
        /* As it is. */
    }

    return value;
}

/*
 * ****************************************************************************************************
 * The HAL, osal and the asserts, as the library sees them
 * ****************************************************************************************************
*/

void assert_failed(uint8_t *file, uint32_t line)
{
    (void)file;
    (void)line;

    asserts++;

    if (!assert_expected)
    {
        TEST_FAIL_MESSAGE("assert_param failed");
    }

    longjmp(assert_jump, 1);
}

uint32_t HAL_GetTick(void)
{
    now++;
    return (uint32_t)(now / MS);
}

void HAL_Delay(uint32_t Delay)
{
    now += (uint64_t)Delay * MS;
}

void osal_pause(void)
{
    pauses++;

    if (rtos)
    {
        now = ((now / MS) + 1U) * MS;
    }
}

void osal_delay_ms(uint32_t ms)
{
    now += (uint64_t)ms * MS;
}

void HAL_GPIO_WritePin(GPIO_TypeDef *GPIOx, uint16_t GPIO_Pin, GPIO_PinState PinState)
{
    TEST_ASSERT_EQUAL_PTR(&port, GPIOx);
    TEST_ASSERT_EQUAL_UINT16(GPIO_PIN_4, GPIO_Pin);

    /* Only an edge tells the reader that a new transfer begins. */
    rule((PinState == GPIO_PIN_SET) || !chip.selected, "chip select was low already");
    chip.selected = (PinState == GPIO_PIN_RESET);
}

HAL_StatusTypeDef HAL_SPI_TransmitReceive(SPI_HandleTypeDef *hspi_, uint8_t *pTxData,
                                          uint8_t *pRxData, uint16_t Size, uint32_t Timeout)
{
    HAL_StatusTypeDef status = HAL_OK;
    uint16_t          i;

    TEST_ASSERT_EQUAL_PTR(&hspi, hspi_);
    TEST_ASSERT_TRUE((Timeout >= 5U) && (Timeout < 100U));

    transfers++;
    rule(chip.selected, "a transfer without chip select");
    rule(Size > 1U, "a transfer of an address alone");

    /* 5 MHz, 1.6 us a byte, and what the CPU takes around it. */
    now += 2U + ((16U * (uint64_t)Size) / 10U);
    chip_run();

    if (transfers == fail_transfer)
    {
        status = HAL_ERROR;
    }
    else if (!chip.present)
    {
        memset(pRxData, chip.line, Size);
    }
    else
    {
        rule((pTxData[0] & 0x01U) == 0U, "an address with its lowest bit set");

        for (i = 1U; i < Size; i++)
        {
            if ((pTxData[0] & 0x80U) != 0U)
            {
                rule((pTxData[i - 1U] & 0x81U) == 0x80U, "a read whose addresses are not reads");
                pRxData[i] = chip_read((pTxData[i - 1U] >> 1) & 0x3FU);
            }
            else
            {
                chip_write((pTxData[0] >> 1) & 0x3FU, pTxData[i]);
            }
        }

        rule(((pTxData[0] & 0x80U) == 0U) || (pTxData[Size - 1U] == 0x00U), "a read that ends open");
    }

    return status;
}

/*
 * ****************************************************************************************************
 * Helpers
 * ****************************************************************************************************
*/

/*****************************************************************************************************/
/**
 * @brief Put a card on the reader, with memory that looks like chance and the keys cards come with.
 */
static card_t *put_card(uint8_t slot, rc522_card_t kind, uint8_t uid_len)
{
    static const struct
    {
        uint8_t  sak;
        uint16_t blocks;
        uint8_t  unit;
        uint8_t  size;

    } kinds[] = {
        { 0x20U, 0U, 0U, 0U },   { 0x09U, 20U, 16U, 0U }, { 0x08U, 64U, 16U, 0U },
        { 0x18U, 256U, 16U, 0U }, { 0x00U, 16U, 4U, 0U },  { 0x00U, 45U, 4U, 0x0FU },
        { 0x00U, 135U, 4U, 0x11U }, { 0x00U, 231U, 4U, 0x13U },
    };
    static const uint8_t trailer[16] = {
        0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0x07U,
        0x80U, 0x69U, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU,
    };
    static const uint8_t version[8] = { 0x00U, 0x04U, 0x04U, 0x02U, 0x01U, 0x00U, 0x00U, 0x03U };

    card_t *card = &cards[slot];
    int    block;
    int    last;
    int    i;

    memset(card, 0, sizeof(*card));
    card->kind    = kind;
    card->uid_len = uid_len;
    card->sak     = kinds[kind].sak;
    card->blocks  = kinds[kind].blocks;
    card->unit    = kinds[kind].unit;

    for (i = 0; i < 10; i++)
    {
        card->uid[i] = (uint8_t)chance();
    }

    /* These begin a number that goes on, so no number of one part has them. */
    if (card->uid[0] == 0x88U)
    {
        card->uid[0] = 0x04U;
    }
    if (card->uid[3] == 0x88U)
    {
        card->uid[3] = 0x05U;
    }

    for (block = 0; block < card->blocks; block++)
    {
        for (i = 0; i < 16; i++)
        {
            card->memory[block][i] = (uint8_t)chance();
        }

        if (card->unit == 16U)
        {
            (void)sector_of(block, &last);
            if (block == last)
            {
                memcpy(card->memory[block], trailer, 16U);
            }
        }
    }

    if (kinds[kind].size != 0U)
    {
        memcpy(card->version, version, 8U);
        card->version[6] = kinds[kind].size;
    }

    card->sector      = -1;
    card->writing     = -1;
    card->no_read     = -1;
    card->no_write    = -1;
    card->locked_from = 0xFF;
    card->since       = now;
    card->present     = true;

    return card;
}

/*****************************************************************************************************/
/**
 * @brief Set the reader up.
 */
static void init_reader(void)
{
    TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_init(&reader, &hspi, &port, GPIO_PIN_4));
}

/*****************************************************************************************************/
/**
 * @brief Set the reader up, and find the one card on it.
 */
static card_t *find_card(rc522_card_t kind, uint8_t uid_len)
{
    card_t *card = put_card(0U, kind, uid_len);

    init_reader();
    TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_find(&reader));
    TEST_ASSERT_EQUAL(kind, reader.data.card);

    return card;
}

/*****************************************************************************************************/
/**
 * @brief The bytes of a card that are the user's, by the test's own count. NULL past the end.
 */
static uint8_t *byte_of(card_t *card, uint16_t address)
{
    uint8_t *byte = NULL;
    int     block;
    int     last;
    int     at    = address;

    if (card->unit == 4U)
    {
        /* Behind them are the lock bytes, the settings and the password. */
        last = (card->kind == RC522_CARD_ULTRALIGHT) ? 16 : (card->blocks - 5);
        if ((4 + (at / 4)) < last)
        {
            byte = &card->memory[4 + (at / 4)][at % 4];
        }
    }
    else
    {
        for (block = 1; (block < card->blocks) && (byte == NULL); block++)
        {
            (void)sector_of(block, &last);
            if (block != last)
            {
                if (at < 16)
                {
                    byte = &card->memory[block][at];
                }
                at -= 16;
            }
        }
    }

    return byte;
}

/*****************************************************************************************************/
/**
 * @brief Check a range against the card, byte by byte.
 */
static void check_range(card_t *card, uint16_t address, const uint8_t *data, uint16_t len)
{
    uint16_t i;

    for (i = 0U; i < len; i++)
    {
        uint8_t *byte = byte_of(card, (uint16_t)(address + i));

        TEST_ASSERT_NOT_NULL(byte);
        TEST_ASSERT_EQUAL_HEX8(*byte, data[i]);
    }
}

/*****************************************************************************************************/
/**
 * @brief Take a card away.
 */
static void take_away(card_t *card)
{
    card->present    = false;
    card->was_halted = false;
    fall_asleep(card);
}

/*****************************************************************************************************/
/**
 * @brief Put a card back, and let it start.
 */
static void put_back(card_t *card)
{
    card->present = true;
    card->since   = now;
    now          += 10U * MS;
}

/*
 * ****************************************************************************************************
 * Unity
 * ****************************************************************************************************
*/

void setUp(void)
{
    memset(&reader, 0xA5, sizeof(reader));
    memset(&chip, 0, sizeof(chip));
    memset(cards, 0, sizeof(cards));

    hspi.Init.CLKPolarity = SPI_POLARITY_LOW;
    hspi.Init.CLKPhase    = SPI_PHASE_1EDGE;
    hspi.Init.DataSize    = SPI_DATASIZE_8BIT;

    now             = 5000U * MS;
    pauses          = 0U;
    transfers       = 0U;
    fail_transfer   = 0U;
    exchanges       = 0U;
    flip_answer     = 0U;
    flip_bit        = -1;
    cut_answer      = 0U;
    error_answer    = 0U;
    spoiled         = false;
    leave_at        = 0U;
    counts_from_bit = false;
    noise           = 1U;
    breaks          = 0U;
    broke           = "";
    asserts         = 0U;
    assert_expected = false;

    chip.present  = true;
    chip.line     = 0xFFU;
    chip.version  = 0x92U;
    chip.start_us = 100U;
    chip.field_on = NEVER;
    chip_reset();
    chip.selected = true;
}

void tearDown(void)
{
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0U, breaks, broke);
    TEST_ASSERT_FALSE_MESSAGE(chip.selected, "chip select left low");
}

/*
 * ****************************************************************************************************
 * Tests
 * ****************************************************************************************************
*/

/*****************************************************************************************************/
/**
 * @brief init checks the reader, sets it up and turns the field on.
 */
static void test_init(void)
{
    static const uint8_t versions[] = { 0x91U, 0x92U, 0x88U, 0xB2U, 0x12U };
    uint8_t              i;
    uint64_t             start;

    for (i = 0U; i < sizeof(versions); i++)
    {
        chip.version = versions[i];
        start        = now;
        init_reader();
        TEST_ASSERT_TRUE((now - start) < (15U * MS));
        TEST_ASSERT_EQUAL_HEX8(versions[i], reader.info.version);
        TEST_ASSERT_NOT_EQUAL(NEVER, chip.field_on);
        TEST_ASSERT_EQUAL_UINT8(0U, reader.data.uid_len);
        TEST_ASSERT_EQUAL(RC522_ERR_NO_CARD, rc522_process(&reader));
    }
}

/*****************************************************************************************************/
/**
 * @brief An SPI set up wrong is refused before any transfer, and so is every call after it.
 */
static void test_init_refuses_a_wrong_spi(void)
{
    static const uint8_t key[6] = { 0 };
    uint8_t              data[16] = { 0 };
    uint8_t              i;

    for (i = 0U; i < 3U; i++)
    {
        hspi.Init.CLKPolarity = (i == 0U) ? SPI_POLARITY_HIGH : SPI_POLARITY_LOW;
        hspi.Init.CLKPhase    = (i == 1U) ? SPI_PHASE_2EDGE : SPI_PHASE_1EDGE;
        hspi.Init.DataSize    = (i == 2U) ? SPI_DATASIZE_4BIT : SPI_DATASIZE_8BIT;

        TEST_ASSERT_EQUAL(RC522_ERR_INVALID, rc522_init(&reader, &hspi, &port, GPIO_PIN_4));
        TEST_ASSERT_EQUAL(RC522_ERR_INVALID, rc522_find(&reader));
        TEST_ASSERT_EQUAL(RC522_ERR_INVALID, rc522_read(&reader, 0U, data, 1U));
        TEST_ASSERT_EQUAL(RC522_ERR_INVALID, rc522_write(&reader, 0U, data, 1U));
        TEST_ASSERT_EQUAL(RC522_ERR_INVALID, rc522_read_block(&reader, 4U, data));
        TEST_ASSERT_EQUAL(RC522_ERR_INVALID, rc522_write_block(&reader, 4U, data));
        TEST_ASSERT_EQUAL(RC522_ERR_INVALID, rc522_set_key(&reader, RC522_KEY_A, key));
        TEST_ASSERT_EQUAL(RC522_ERR_INVALID, rc522_set_password(&reader, NULL));
        TEST_ASSERT_EQUAL(RC522_ERR_INVALID, rc522_process(&reader));
    }

    TEST_ASSERT_EQUAL_UINT32(0U, transfers);
    chip.selected = false;
}

/*****************************************************************************************************/
/**
 * @brief No reader on the SPI is told, whichever way the line lies, and in good time.
 */
static void test_init_finds_no_reader(void)
{
    uint64_t start = now;

    chip.present = false;
    TEST_ASSERT_EQUAL(RC522_ERR_NO_DEVICE, rc522_init(&reader, &hspi, &port, GPIO_PIN_4));
    TEST_ASSERT_TRUE((now - start) < (60U * MS));
    TEST_ASSERT_EQUAL(RC522_ERR_INVALID, rc522_find(&reader));

    chip.line = 0x00U;
    TEST_ASSERT_EQUAL(RC522_ERR_NO_DEVICE, rc522_init(&reader, &hspi, &port, GPIO_PIN_4));
    TEST_ASSERT_EQUAL(RC522_ERR_INVALID, rc522_find(&reader));
}

/*****************************************************************************************************/
/**
 * @brief A reader that takes its time to start is waited for.
 */
static void test_init_waits_for_a_slow_reader(void)
{
    uint64_t start = now;

    chip.start_us = 40U * MS;
    (void)find_card(RC522_CARD_CLASSIC_1K, 4U);
    TEST_ASSERT_TRUE((now - start) >= (40U * MS));
}

/*****************************************************************************************************/
/**
 * @brief Every transfer of init may fail, and is told.
 */
static void test_init_reports_a_failed_transfer(void)
{
    uint32_t good;
    uint32_t i;

    /* With an RTOS only, where the reader is asked a fixed number of times. */
    if (rtos)
    {
        init_reader();
        good = transfers;

        for (i = 1U; i <= good; i++)
        {
            transfers     = 0U;
            fail_transfer = i;
            TEST_ASSERT_EQUAL(RC522_ERR_SPI, rc522_init(&reader, &hspi, &port, GPIO_PIN_4));
            TEST_ASSERT_EQUAL(RC522_ERR_INVALID, rc522_find(&reader));
        }

        fail_transfer = 0U;
    }

    init_reader();
}

/*****************************************************************************************************/
/**
 * @brief A card the program before had put to sleep is found after init.
 */
static void test_init_wakes_what_lies_there(void)
{
    card_t *card = put_card(0U, RC522_CARD_CLASSIC_1K, 4U);

    chip_write(0x14U, 0x83U);
    now             += 100U * MS;
    card->state      = CARD_HALT;
    card->was_halted = true;

    init_reader();
    TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_find(&reader));
}

/*****************************************************************************************************/
/**
 * @brief Every kind of card is told, with its number and how much it holds.
 */
static void test_finds_every_kind(void)
{
    static const struct
    {
        rc522_card_t kind;
        uint8_t      uid_len;
        uint16_t     size;

    } cases[] = {
        { RC522_CARD_OTHER, 4U, 0U },          { RC522_CARD_OTHER, 7U, 0U },
        { RC522_CARD_OTHER, 10U, 0U },         { RC522_CARD_MINI, 4U, 224U },
        { RC522_CARD_CLASSIC_1K, 4U, 752U },   { RC522_CARD_CLASSIC_1K, 7U, 752U },
        { RC522_CARD_CLASSIC_4K, 4U, 3440U },  { RC522_CARD_CLASSIC_4K, 7U, 3440U },
        { RC522_CARD_ULTRALIGHT, 7U, 48U },    { RC522_CARD_NTAG213, 7U, 144U },
        { RC522_CARD_NTAG215, 7U, 504U },      { RC522_CARD_NTAG216, 7U, 888U },
    };
    uint8_t i;
    card_t  *card;

    for (i = 0U; i < (sizeof(cases) / sizeof(cases[0])); i++)
    {
        card = find_card(cases[i].kind, cases[i].uid_len);
        TEST_ASSERT_EQUAL_UINT8(cases[i].uid_len, reader.data.uid_len);
        TEST_ASSERT_EQUAL_HEX8_ARRAY(card->uid, reader.data.uid, cases[i].uid_len);
        TEST_ASSERT_EQUAL_HEX8(card->sak, reader.data.sak);
        TEST_ASSERT_EQUAL_UINT16(cases[i].size, reader.data.size);

        /* The last byte is the last. */
        if (cases[i].size != 0U)
        {
            TEST_ASSERT_NOT_NULL(byte_of(card, (uint16_t)(cases[i].size - 1U)));
            TEST_ASSERT_NULL(byte_of(card, cases[i].size));
        }
    }
}

/*****************************************************************************************************/
/**
 * @brief The SAK of cards that are not quite one of these.
 */
static void test_tells_a_card_by_its_sak(void)
{
    static const struct
    {
        uint8_t      sak;
        rc522_card_t kind;

    } cases[] = {
        { 0x08U, RC522_CARD_CLASSIC_1K }, { 0x88U, RC522_CARD_CLASSIC_1K },
        { 0x28U, RC522_CARD_CLASSIC_1K }, { 0x19U, RC522_CARD_CLASSIC_1K },
        { 0x18U, RC522_CARD_CLASSIC_4K }, { 0x38U, RC522_CARD_CLASSIC_4K },
        { 0x98U, RC522_CARD_CLASSIC_4K }, { 0x09U, RC522_CARD_MINI },
        { 0x20U, RC522_CARD_OTHER },      { 0x10U, RC522_CARD_OTHER },
        { 0x01U, RC522_CARD_OTHER },      { 0x60U, RC522_CARD_OTHER },
    };
    uint8_t i;

    for (i = 0U; i < (sizeof(cases) / sizeof(cases[0])); i++)
    {
        put_card(0U, RC522_CARD_CLASSIC_1K, 4U)->sak = cases[i].sak;
        init_reader();
        TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_find(&reader));
        TEST_ASSERT_EQUAL(cases[i].kind, reader.data.card);
        TEST_ASSERT_EQUAL_HEX8(cases[i].sak, reader.data.sak);
    }
}

/*****************************************************************************************************/
/**
 * @brief A relative of the NTAG that is none of the three is read as an Ultralight.
 */
static void test_a_relative_is_an_ultralight(void)
{
    static const uint8_t versions[][8] = {
        { 0x00U, 0x04U, 0x03U, 0x01U, 0x01U, 0x00U, 0x0BU, 0x03U }, /* Ultralight EV1. */
        { 0x00U, 0x04U, 0x04U, 0x01U, 0x01U, 0x00U, 0x0BU, 0x03U }, /* NTAG210.        */
        { 0x00U, 0x04U, 0x03U, 0x01U, 0x01U, 0x00U, 0x0FU, 0x03U }, /* No NTAG.        */
        { 0x00U, 0x04U, 0x03U, 0x01U, 0x01U, 0x00U, 0x11U, 0x03U },
        { 0x00U, 0x04U, 0x03U, 0x01U, 0x01U, 0x00U, 0x13U, 0x03U },
    };
    uint8_t i;
    uint8_t data[48];
    card_t  *card;

    for (i = 0U; i < 5U; i++)
    {
        card = put_card(0U, RC522_CARD_ULTRALIGHT, 7U);
        memcpy(card->version, versions[i], 8U);
        init_reader();
        TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_find(&reader));
        TEST_ASSERT_EQUAL(RC522_CARD_ULTRALIGHT, reader.data.card);
        TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read(&reader, 0U, data, 48U));
        check_range(card, 0U, data, 48U);
    }
}

/*****************************************************************************************************/
/**
 * @brief A card is found once for as long as it lies there, whatever was done with it.
 */
static void test_finds_a_card_once(void)
{
    static const rc522_card_t kinds[] = {
        RC522_CARD_OTHER, RC522_CARD_CLASSIC_1K, RC522_CARD_ULTRALIGHT, RC522_CARD_NTAG215,
    };
    uint8_t  data[16];
    uint8_t  i;
    uint8_t  k;
    uint32_t sent;
    card_t   *card;

    for (i = 0U; i < 4U; i++)
    {
        card = find_card(kinds[i], 7U);

        for (k = 0U; k < 5U; k++)
        {
            TEST_ASSERT_EQUAL(RC522_ERR_NO_CARD, rc522_find(&reader));
        }

        take_away(card);
        TEST_ASSERT_EQUAL(RC522_ERR_NO_CARD, rc522_find(&reader));
        put_back(card);
        TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_find(&reader));

        /* Awake and with a sector open, or asleep over an error. */
        if (kinds[i] != RC522_CARD_OTHER)
        {
            TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read(&reader, 0U, data, 4U));
        }
        TEST_ASSERT_EQUAL(RC522_ERR_NO_CARD, rc522_find(&reader));

        take_away(card);
        put_back(card);
        TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_find(&reader));

        if (kinds[i] != RC522_CARD_OTHER)
        {
            card->no_read = 5;
            TEST_ASSERT_EQUAL(RC522_ERR_REFUSED, rc522_read_block(&reader, 5U, data));
        }
        TEST_ASSERT_EQUAL(RC522_ERR_NO_CARD, rc522_find(&reader));

        /* It was let go of, so there is none to read. */
        sent = exchanges;
        TEST_ASSERT_EQUAL(RC522_ERR_NO_CARD, rc522_read(&reader, 0U, data, 4U));
        TEST_ASSERT_EQUAL_UINT32(sent, exchanges);
    }
}

/*****************************************************************************************************/
/**
 * @brief Another card in place of the one before is found at the first look.
 */
static void test_another_card_in_its_place(void)
{
    static const uint8_t wrong[6] = { 0 };
    uint8_t              right[6];
    uint8_t              data[16];
    uint8_t              i;
    card_t               *first;
    card_t               *second;

    memset(right, 0xFF, sizeof(right));

    for (i = 0U; i < 3U; i++)
    {
        first = find_card(RC522_CARD_CLASSIC_1K, (i == 2U) ? 7U : 4U);
        TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read(&reader, 0U, data, 16U));

        if (i > 0U)
        {
            /* Lost, so it is called by its number first. */
            TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_set_key(&reader, RC522_KEY_A, wrong));
            TEST_ASSERT_EQUAL(RC522_ERR_KEY, rc522_read(&reader, 0U, data, 16U));
            TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_set_key(&reader, RC522_KEY_A, right));
        }

        take_away(first);
        second = put_card(1U, RC522_CARD_CLASSIC_1K, 4U);
        now   += 10U * MS;

        TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_find(&reader));
        TEST_ASSERT_EQUAL_HEX8_ARRAY(second->uid, reader.data.uid, 4U);

        /* The sector that was open on the first is not on this one. */
        TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read(&reader, 0U, data, 16U));
        check_range(second, 0U, data, 16U);
        take_away(second);
        TEST_ASSERT_EQUAL(RC522_ERR_NO_CARD, rc522_find(&reader));
    }
}

/*****************************************************************************************************/
/**
 * @brief Cards that lie there together are found one after the other, and each once.
 */
static void find_all(uint8_t count)
{
    bool    seen[CARDS] = { false };
    uint8_t i;
    uint8_t k;

    init_reader();

    for (i = 0U; i < count; i++)
    {
        TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_find(&reader));

        for (k = 0U; k < count; k++)
        {
            if ((cards[k].uid_len == reader.data.uid_len) &&
                (memcmp(cards[k].uid, reader.data.uid, reader.data.uid_len) == 0))
            {
                TEST_ASSERT_FALSE_MESSAGE(seen[k], "found twice");
                seen[k] = true;
                TEST_ASSERT_EQUAL(cards[k].kind, reader.data.card);
            }
        }
    }

    for (k = 0U; k < count; k++)
    {
        TEST_ASSERT_TRUE_MESSAGE(seen[k], "not found");
    }

    TEST_ASSERT_EQUAL(RC522_ERR_NO_CARD, rc522_find(&reader));
}

/*****************************************************************************************************/
/**
 * @brief Two cards that differ in one bit, for every bit there is.
 */
static void test_two_cards_that_differ_in_a_bit(void)
{
    uint8_t bit;
    uint8_t mode;

    for (mode = 0U; mode < 2U; mode++)
    {
        counts_from_bit = (mode == 1U);

        for (bit = 0U; bit < 32U; bit++)
        {
            (void)put_card(0U, RC522_CARD_CLASSIC_1K, 4U);
            cards[1]              = cards[0];
            cards[1].uid[bit / 8U] ^= (uint8_t)(1U << (bit % 8U));
            find_all(2U);
        }

        for (bit = 0U; bit < 56U; bit++)
        {
            (void)put_card(0U, RC522_CARD_NTAG213, 7U);
            cards[1]              = cards[0];
            cards[1].uid[bit / 8U] ^= (uint8_t)(1U << (bit % 8U));
            find_all(2U);
        }
    }
}

/*****************************************************************************************************/
/**
 * @brief Up to six cards of any kind, with numbers near to each other and far.
 */
static void test_many_cards_at_once(void)
{
    static const rc522_card_t kinds[] = {
        RC522_CARD_CLASSIC_1K, RC522_CARD_NTAG213, RC522_CARD_ULTRALIGHT,
        RC522_CARD_OTHER, RC522_CARD_CLASSIC_4K,
    };
    uint16_t round;
    uint8_t  count;
    uint8_t  i;
    uint8_t  k;
    bool     same;

    for (round = 0U; round < 300U; round++)
    {
        memset(cards, 0, sizeof(cards));
        counts_from_bit = ((round & 1U) != 0U);
        count           = (uint8_t)(2U + (chance() % (CARDS - 1U)));

        for (i = 0U; i < count; i++)
        {
            do
            {
                (void)put_card(i, kinds[chance() % 5U], (uint8_t)(4U + (3U * (chance() % 3U))));

                /* Every other round the numbers have only a few bits of their own. */
                if ((round & 2U) != 0U)
                {
                    for (k = 0U; k < 10U; k++)
                    {
                        cards[i].uid[k] = (uint8_t)(0x10U | (cards[i].uid[k] & 0x81U));
                    }
                }

                same = false;
                for (k = 0U; k < i; k++)
                {
                    same = same || (memcmp(cards[k].uid, cards[i].uid, 4U) == 0);
                }
            }
            while (same);
        }

        find_all(count);
    }
}

/*****************************************************************************************************/
/**
 * @brief With two cards there, each is read by itself, and the other stays as it was.
 */
static void test_reads_one_of_two(void)
{
    card_t  *card;
    uint8_t data[32];
    uint8_t i;

    (void)put_card(0U, RC522_CARD_CLASSIC_1K, 4U);
    (void)put_card(1U, RC522_CARD_NTAG215, 7U);
    init_reader();

    for (i = 0U; i < 2U; i++)
    {
        TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_find(&reader));
        card = (reader.data.uid_len == 4U) ? &cards[0] : &cards[1];

        TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read(&reader, 40U, data, 32U));
        check_range(card, 40U, data, 32U);

        /* Asleep over an error, and called by its number among the two. */
        card->no_read = 6;
        TEST_ASSERT_EQUAL(RC522_ERR_REFUSED, rc522_read_block(&reader, 6U, data));
        card->no_read = -1;
        TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read(&reader, 40U, data, 32U));
        check_range(card, 40U, data, 32U);
    }

    TEST_ASSERT_EQUAL(RC522_ERR_NO_CARD, rc522_find(&reader));
}

/*****************************************************************************************************/
/**
 * @brief The whole of every card, read at once and in pieces of every size.
 */
static void test_reads_every_byte(void)
{
    static uint8_t data[3440];
    rc522_card_t   kind;
    card_t         *card;
    uint16_t       size;
    uint16_t       address;
    uint16_t       len;
    uint16_t       i;

    for (kind = RC522_CARD_MINI; kind <= RC522_CARD_NTAG216; kind++)
    {
        card = find_card(kind, 7U);
        size = reader.data.size;

        memset(data, 0, sizeof(data));
        TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read(&reader, 0U, data, size));
        check_range(card, 0U, data, size);

        for (i = 0U; i < 60U; i++)
        {
            address = (uint16_t)(chance() % size);
            len     = (uint16_t)(1U + (chance() % 70U));
            len     = (len > (size - address)) ? (uint16_t)(size - address) : len;

            memset(data, 0xA5, sizeof(data));
            TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read(&reader, address, data, len));
            check_range(card, address, data, len);
            TEST_ASSERT_EQUAL_HEX8_MESSAGE(0xA5U, data[len], "wrote past the end");
        }
    }
}

/*****************************************************************************************************/
/**
 * @brief Writes of every size change their bytes and no other, wherever they begin.
 */
static void test_writes_only_what_is_meant(void)
{
    static card_t  before;
    static uint8_t data[3440];
    rc522_card_t   kind;
    card_t         *card;
    uint16_t       size;
    uint16_t       address;
    uint16_t       len;
    uint16_t       i;
    uint16_t       k;

    for (kind = RC522_CARD_MINI; kind <= RC522_CARD_NTAG216; kind++)
    {
        card = find_card(kind, 7U);
        size = reader.data.size;

        for (i = 0U; i < 60U; i++)
        {
            address = (i == 0U) ? 0U : (uint16_t)(chance() % size);
            len     = (i == 0U) ? size : (uint16_t)(1U + (chance() % 70U));
            len     = (len > (size - address)) ? (uint16_t)(size - address) : len;

            for (k = 0U; k < len; k++)
            {
                data[k] = (uint8_t)chance();
            }

            before = *card;
            TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_write(&reader, address, data, len));
            check_range(card, address, data, len);

            for (k = 0U; k < len; k++)
            {
                *byte_of(&before, (uint16_t)(address + k)) = data[k];
            }
            TEST_ASSERT_EQUAL_MEMORY(before.memory, card->memory, sizeof(before.memory));
        }
    }
}

/*****************************************************************************************************/
/**
 * @brief Ranges past the end, and none at all, are refused with no word to the card.
 */
static void test_refuses_what_is_not_there(void)
{
    rc522_card_t kind;
    uint8_t      data[16] = { 0 };
    uint32_t     sent;
    uint16_t     size;

    for (kind = RC522_CARD_OTHER; kind <= RC522_CARD_NTAG216; kind++)
    {
        (void)find_card(kind, 7U);
        size = reader.data.size;
        sent = exchanges;

        TEST_ASSERT_EQUAL(RC522_ERR_INVALID, rc522_read(&reader, 0U, data, 0U));
        TEST_ASSERT_EQUAL(RC522_ERR_INVALID, rc522_read(&reader, size, data, 1U));
        TEST_ASSERT_EQUAL(RC522_ERR_INVALID, rc522_read(&reader, 0U, data, size + 1U));
        TEST_ASSERT_EQUAL(RC522_ERR_INVALID, rc522_read(&reader, 0xFFFFU, data, 2U));
        TEST_ASSERT_EQUAL(RC522_ERR_INVALID, rc522_read(&reader, 2U, data, 0xFFFFU));
        TEST_ASSERT_EQUAL(RC522_ERR_INVALID, rc522_write(&reader, 0U, data, 0U));
        TEST_ASSERT_EQUAL(RC522_ERR_INVALID, rc522_write(&reader, size, data, 1U));

        if (kind <= RC522_CARD_CLASSIC_1K)
        {
            TEST_ASSERT_EQUAL(RC522_ERR_INVALID,
                              rc522_read_block(&reader, (uint8_t)cards[0].blocks, data));
            TEST_ASSERT_EQUAL(RC522_ERR_INVALID,
                              rc522_write_block(&reader, (uint8_t)cards[0].blocks, data));
        }

        TEST_ASSERT_EQUAL_UINT32(sent, exchanges);

        /* It was no error of the card's, and is no end to it. */
        if (size != 0U)
        {
            TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read(&reader, size - 1U, data, 1U));
        }
    }
}

/*****************************************************************************************************/
/**
 * @brief Before a card was found there is none to read.
 */
static void test_no_card_to_read(void)
{
    uint8_t data[16];

    init_reader();
    TEST_ASSERT_EQUAL(RC522_ERR_NO_CARD, rc522_read(&reader, 0U, data, 1U));
    TEST_ASSERT_EQUAL(RC522_ERR_NO_CARD, rc522_write(&reader, 0U, data, 1U));
    TEST_ASSERT_EQUAL(RC522_ERR_NO_CARD, rc522_read_block(&reader, 4U, data));
    TEST_ASSERT_EQUAL(RC522_ERR_NO_CARD, rc522_find(&reader));
}

/*****************************************************************************************************/
/**
 * @brief Blocks by their own number, with the maker's and the ones with the keys.
 */
static void test_blocks_by_number(void)
{
    rc522_card_t kind;
    card_t       *card;
    uint8_t      data[17];
    uint8_t      bytes[16];
    uint16_t     block;
    int          trailer = -1;
    uint8_t      i;

    for (kind = RC522_CARD_MINI; kind <= RC522_CARD_NTAG216; kind++)
    {
        card = find_card(kind, 7U);

        for (block = 0U; block < card->blocks; block++)
        {
            memset(data, 0xA5, sizeof(data));
            TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read_block(&reader, (uint8_t)block, data));
            TEST_ASSERT_EQUAL_HEX8(0xA5U, data[card->unit]);

            if (card->unit == 16U)
            {
                (void)sector_of(block, &trailer);
            }

            /* The card does not give key A away. */
            i = ((int)block == trailer) ? 6U : 0U;
            TEST_ASSERT_EQUAL_HEX8_ARRAY(&card->memory[block][i], &data[i], card->unit - i);

            for (i = 0U; i < 16U; i++)
            {
                bytes[i] = (uint8_t)chance();
            }

            if ((block >= 2U) && ((int)block != trailer))
            {
                TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_write_block(&reader, (uint8_t)block, bytes));
                TEST_ASSERT_EQUAL_HEX8_ARRAY(bytes, card->memory[block], card->unit);
            }
        }

        TEST_ASSERT_EQUAL(RC522_ERR_REFUSED, rc522_write_block(&reader, 0U, bytes));
    }
}

/*****************************************************************************************************/
/**
 * @brief Keys that were changed are the ones that open, and access bits that would lock for ever
 *        are not written.
 */
static void test_changes_the_keys(void)
{
    uint8_t  trailer[16] = {
        0xA1U, 0xA2U, 0xA3U, 0xA4U, 0xA5U, 0xA6U, 0xFFU, 0x07U,
        0x80U, 0x69U, 0xB1U, 0xB2U, 0xB3U, 0xB4U, 0xB5U, 0xB6U,
    };
    uint8_t  bad[16];
    uint8_t  data[16];
    uint8_t  bit;
    uint32_t sent;
    card_t   *card = find_card(RC522_CARD_CLASSIC_4K, 4U);

    /* Each of the 24 bits by itself. */
    sent = exchanges;
    for (bit = 0U; bit < 24U; bit++)
    {
        memcpy(bad, trailer, 16U);
        bad[6U + (bit / 8U)] ^= (uint8_t)(1U << (bit % 8U));
        TEST_ASSERT_EQUAL(RC522_ERR_INVALID, rc522_write_block(&reader, 7U, bad));
        TEST_ASSERT_EQUAL(RC522_ERR_INVALID, rc522_write_block(&reader, 143U, bad));
    }
    TEST_ASSERT_EQUAL_UINT32(sent, exchanges);

    /* A block with data may have anything there. */
    TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_write_block(&reader, 6U, bad));
    TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_write_block(&reader, 131U, bad));

    TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_write_block(&reader, 7U, trailer));
    TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_write_block(&reader, 143U, trailer));

    TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read_block(&reader, 8U, data));
    TEST_ASSERT_EQUAL(RC522_ERR_KEY, rc522_read_block(&reader, 4U, data));
    TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_set_key(&reader, RC522_KEY_A, trailer));
    TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read_block(&reader, 4U, data));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(card->memory[4], data, 16U);
    TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_set_key(&reader, RC522_KEY_B, &trailer[10]));
    TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read_block(&reader, 142U, data));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(card->memory[142], data, 16U);
}

/*****************************************************************************************************/
/**
 * @brief A wrong key is told from a card that is gone, and the right one opens after it.
 */
static void test_a_wrong_key(void)
{
    static const uint8_t wrong[6] = { 1U, 2U, 3U, 4U, 5U, 6U };
    uint8_t              right[6];
    uint8_t              data[16];
    uint8_t              uid_len;
    card_t               *card;

    memset(right, 0xFF, sizeof(right));

    for (uid_len = 4U; uid_len <= 7U; uid_len += 3U)
    {
        chip.ends_wrong = (uid_len == 7U);
        card            = find_card(RC522_CARD_CLASSIC_1K, uid_len);

        TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_set_key(&reader, RC522_KEY_A, wrong));
        TEST_ASSERT_EQUAL(RC522_ERR_KEY, rc522_read(&reader, 100U, data, 16U));
        TEST_ASSERT_EQUAL(RC522_ERR_KEY, rc522_write(&reader, 100U, data, 16U));
        TEST_ASSERT_EQUAL_UINT32(2U, card->wrong);

        TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_set_key(&reader, RC522_KEY_A, right));
        TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read(&reader, 100U, data, 16U));
        check_range(card, 100U, data, 16U);

        /* Wrong for a sector after one that is open. */
        chip.ends_wrong = false;
        TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_set_key(&reader, RC522_KEY_A, wrong));
        TEST_ASSERT_EQUAL(RC522_ERR_KEY, rc522_read(&reader, 300U, data, 16U));
        TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_set_key(&reader, RC522_KEY_A, right));
        TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read(&reader, 300U, data, 16U));

        take_away(card);
        TEST_ASSERT_EQUAL(RC522_ERR_NO_CARD, rc522_read(&reader, 0U, data, 16U));
    }

    TEST_ASSERT_EQUAL(RC522_ERR_INVALID, rc522_set_key(&reader, (rc522_key_t)0x62, right));
    TEST_ASSERT_EQUAL(RC522_ERR_INVALID, rc522_set_key(&reader, (rc522_key_t)0, right));
}

/*****************************************************************************************************/
/**
 * @brief A sector is opened once for as long as it is read.
 */
static void test_opens_a_sector_once(void)
{
    uint8_t  data[96];
    uint32_t i;
    card_t   *card = find_card(RC522_CARD_CLASSIC_1K, 4U);

    for (i = 0U; i < 5U; i++)
    {
        TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read(&reader, 32U, data, 48U));
        check_range(card, 32U, data, 48U);
    }
    TEST_ASSERT_EQUAL_UINT32(1U, card->opened);

    /* 80 to 175 is in sectors 2 and 3. */
    TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read(&reader, 80U, data, 96U));
    check_range(card, 80U, data, 96U);
    TEST_ASSERT_EQUAL_UINT32(3U, card->opened);
}

/*****************************************************************************************************/
/**
 * @brief The password of an NTAG opens what is behind it, and is given once.
 */
static void test_a_password(void)
{
    static const uint8_t right[4] = { 0xDEU, 0xADU, 0xBEU, 0xEFU };
    static const uint8_t wrong[4] = { 1U, 2U, 3U, 4U };
    uint8_t              data[64];
    uint32_t             sent;
    card_t               *card = find_card(RC522_CARD_NTAG213, 7U);

    memcpy(card->password, right, 4U);
    card->locked_from  = 20;
    card->locked_reads = true;

    /* Page 20 is byte 64. */
    TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read(&reader, 0U, data, 64U));
    check_range(card, 0U, data, 64U);
    TEST_ASSERT_EQUAL(RC522_ERR_REFUSED, rc522_read(&reader, 56U, data, 16U));
    TEST_ASSERT_EQUAL(RC522_ERR_REFUSED, rc522_write(&reader, 64U, data, 4U));

    TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_set_password(&reader, wrong));
    TEST_ASSERT_EQUAL(RC522_ERR_KEY, rc522_read(&reader, 64U, data, 16U));
    TEST_ASSERT_EQUAL_UINT32(1U, card->wrong);

    TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_set_password(&reader, right));
    TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read(&reader, 64U, data, 64U));
    check_range(card, 64U, data, 64U);
    TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_write(&reader, 65U, data, 9U));
    check_range(card, 65U, data, 9U);

    sent = exchanges;
    TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read(&reader, 64U, data, 16U));
    TEST_ASSERT_EQUAL_UINT32(sent + 1U, exchanges);

    /* Another one is given to the card, though it is open. */
    TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_set_password(&reader, wrong));
    TEST_ASSERT_EQUAL(RC522_ERR_KEY, rc522_read(&reader, 64U, data, 16U));
    TEST_ASSERT_EQUAL_UINT32(2U, card->wrong);

    TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_set_password(&reader, NULL));
    take_away(card);
    TEST_ASSERT_EQUAL(RC522_ERR_NO_CARD, rc522_read(&reader, 0U, data, 4U));
    put_back(card);
    TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_find(&reader));
    TEST_ASSERT_EQUAL(RC522_ERR_REFUSED, rc522_read(&reader, 64U, data, 4U));
    TEST_ASSERT_EQUAL_UINT32(2U, card->wrong);
}

/*****************************************************************************************************/
/**
 * @brief A password is for NTAG cards alone.
 */
static void test_a_password_and_other_cards(void)
{
    static const uint8_t password[4] = { 1U, 2U, 3U, 4U };
    rc522_card_t         kind;
    uint8_t              data[48];
    card_t               *card;

    for (kind = RC522_CARD_MINI; kind <= RC522_CARD_ULTRALIGHT; kind++)
    {
        card = find_card(kind, 7U);
        TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_set_password(&reader, password));
        TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read(&reader, 0U, data, 48U));
        check_range(card, 0U, data, 48U);
    }
}

/*****************************************************************************************************/
/**
 * @brief What the card refuses is told, and the next call works.
 */
static void test_a_refusal(void)
{
    static card_t before;
    rc522_card_t  kind;
    card_t        *card;
    uint16_t      address;
    uint8_t       data[48];

    for (kind = RC522_CARD_MINI; kind <= RC522_CARD_NTAG216; kind++)
    {
        card           = find_card(kind, 7U);
        card->no_read  = 6;
        card->no_write = 5;

        TEST_ASSERT_EQUAL(RC522_ERR_REFUSED, rc522_read_block(&reader, 6U, data));
        TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read_block(&reader, 5U, data));

        /* With its lowest bit set, a no is about the frame and not about the block. */
        flip_answer = exchanges + 1U;
        flip_bit    = 0;
        TEST_ASSERT_EQUAL(RC522_ERR_CARD, rc522_read_block(&reader, 6U, data));
        flip_answer = 0U;
        TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read_block(&reader, 5U, data));
        TEST_ASSERT_EQUAL_HEX8_ARRAY(card->memory[5], data, card->unit);
        TEST_ASSERT_EQUAL(RC522_ERR_REFUSED, rc522_write_block(&reader, 5U, data));
        TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_write_block(&reader, 6U, data));
        TEST_ASSERT_EQUAL_HEX8_ARRAY(data, card->memory[6], card->unit);

        /* A write of 2 bytes, refused after the rest of the block was read. The next one
           is about another block, and has to read that. */
        card->no_read = -1;
        address       = (card->unit == 16U) ? 50U : 6U;
        TEST_ASSERT_EQUAL(RC522_ERR_REFUSED, rc522_write(&reader, address, data, 2U));
        before = *card;
        TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_write(&reader, 1U, data, 2U));
        TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read(&reader, 0U, data, 16U));
        check_range(&before, 0U, data, 1U);
        check_range(card, 0U, data, 16U);
        TEST_ASSERT_EQUAL_HEX8(*byte_of(&before, 3U), *byte_of(card, 3U));
    }
}

/*****************************************************************************************************/
/**
 * @brief A read and a write whose every step may go wrong. Returns what the last of them said.
 */
static rc522_err_t find_read_write(uint8_t *data)
{
    rc522_err_t err = rc522_find(&reader);

    if (err == RC522_ERR_NONE)
    {
        err = rc522_read(&reader, 5U, data, 40U);
    }

    if (err == RC522_ERR_NONE)
    {
        err = rc522_write(&reader, 3U, data, 30U);
    }

    return err;
}

/*****************************************************************************************************/
/**
 * @brief A bit lost on the air, in any answer: never taken for good, and the next try works.
 */
static void test_a_lost_bit(void)
{
    static const rc522_card_t kinds[] = {
        RC522_CARD_CLASSIC_1K, RC522_CARD_ULTRALIGHT, RC522_CARD_NTAG215,
    };
    static card_t before;
    uint8_t       data[40];
    uint8_t       want[40];
    uint8_t       more[4];
    uint8_t       i;
    uint8_t       k;
    uint32_t      at;
    uint32_t      steps;
    card_t        *card;
    rc522_err_t   err;

    for (i = 0U; i < 3U; i++)
    {
        /* How many there are when all goes well. */
        (void)put_card(0U, kinds[i], 7U);
        init_reader();
        exchanges = 0U;
        TEST_ASSERT_EQUAL(RC522_ERR_NONE, find_read_write(data));
        steps = exchanges;

        for (at = 1U; at <= (4U * steps); at++)
        {
            card         = put_card(0U, kinds[i], 7U);
            before       = *card;
            exchanges    = 0U;
            flip_answer  = ((at & 1U) != 0U) ? ((at / 4U) + 1U) : 0U;
            error_answer = ((at & 1U) == 0U) ? ((at / 4U) + 1U) : 0U;
            spoiled      = false;
            init_reader();

            err = find_read_write(data);
            TEST_ASSERT_NOT_EQUAL(RC522_ERR_BUSY, err);
            TEST_ASSERT_NOT_EQUAL(RC522_ERR_TIMEOUT, err);

            if (err == RC522_ERR_NONE)
            {
                /* The answer to a call may be anything. The first Ultralight gets a second one,
                   as it sleeps over the question of what it is. */
                TEST_ASSERT_TRUE(!spoiled || ((flip_answer + error_answer) == 1U) ||
                                 ((kinds[i] == RC522_CARD_ULTRALIGHT) &&
                                  ((flip_answer + error_answer) == 7U)));
                TEST_ASSERT_EQUAL_HEX8_ARRAY(card->uid, reader.data.uid, 7U);
                TEST_ASSERT_EQUAL(kinds[i], reader.data.card);
            }
            else
            {
                flip_answer  = 0U;
                error_answer = 0U;

                /* Not found yet, or found and to be read again. */
                if ((reader.priv.link == 0U) && (rc522_find(&reader) != RC522_ERR_NONE))
                {
                    TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_find(&reader));
                }
                TEST_ASSERT_EQUAL(kinds[i], reader.data.card);
            }

            flip_answer  = 0U;
            error_answer = 0U;

            for (k = 0U; k < 40U; k++)
            {
                want[k] = *byte_of(&before, (uint16_t)(5U + k));
            }

            /* Whatever was written was the right bytes at the right place, or nothing. */
            for (k = 0U; k < 30U; k++)
            {
                uint8_t is = *byte_of(card, (uint16_t)(3U + k));

                TEST_ASSERT_TRUE((is == want[k]) || (is == *byte_of(&before, (uint16_t)(3U + k))));
            }

            TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read(&reader, 40U, more, 4U));
            check_range(card, 40U, more, 4U);
            TEST_ASSERT_EQUAL(RC522_ERR_NO_CARD, rc522_find(&reader));
        }
    }
}

/*****************************************************************************************************/
/**
 * @brief An answer that ends too soon, or is longer than it should be, is never taken for good.
 */
static void test_an_answer_of_another_length(void)
{
    static const rc522_card_t kinds[] = { RC522_CARD_CLASSIC_1K, RC522_CARD_NTAG215 };
    static const uint8_t      bits[]  = { 3U, 4U, 8U, 12U, 16U, 24U, 32U, 80U, 144U, 152U };
    uint8_t                   data[40];
    uint8_t                   i;
    uint8_t                   k;
    uint32_t                  at;
    uint32_t                  steps;
    rc522_err_t               err;

    for (i = 0U; i < 2U; i++)
    {
        (void)put_card(0U, kinds[i], 7U);
        init_reader();
        exchanges = 0U;
        TEST_ASSERT_EQUAL(RC522_ERR_NONE, find_read_write(data));
        steps = exchanges;

        for (at = 2U; at <= steps; at++)
        {
            for (k = 0U; k < sizeof(bits); k++)
            {
                (void)put_card(0U, kinds[i], 7U);
                init_reader();
                exchanges  = 0U;
                spoiled    = false;
                cut_answer = at;
                cut_bits   = bits[k];
                err        = find_read_write(data);
                cut_answer = 0U;

                /* The first 4 bits of what an NTAG says it is are a card's no as well. */
                TEST_ASSERT_TRUE(((err != RC522_ERR_NONE) == spoiled) ||
                                 ((i == 1U) && (at == 6U) && (cut_bits == 4U)));
            }
        }
    }
}

/*****************************************************************************************************/
/**
 * @brief Each bit of the number, of the SAK, of what a card says it is and of its bytes counts.
 */
static void test_every_bit_of_an_answer(void)
{
    /* A look at an NTAG: call, number, select, number, select, version. Then a read. */
    static const uint8_t bits[] = { 16U, 40U, 24U, 40U, 24U, 80U, 144U };
    uint8_t              data[16];
    uint8_t              at;
    uint8_t              bit;
    rc522_err_t          err;

    for (at = 2U; at <= sizeof(bits); at++)
    {
        for (bit = 0U; bit < bits[at - 1U]; bit++)
        {
            (void)put_card(0U, RC522_CARD_NTAG216, 7U);
            init_reader();
            exchanges   = 0U;
            spoiled     = false;
            flip_answer = at;
            flip_bit    = bit;

            err = rc522_find(&reader);
            if (err == RC522_ERR_NONE)
            {
                err = rc522_read(&reader, 0U, data, 16U);
            }
            TEST_ASSERT_TRUE(spoiled);
            TEST_ASSERT_EQUAL(RC522_ERR_CARD, err);
        }
    }
}

/*****************************************************************************************************/
/**
 * @brief One error after the other is no harm to the read that comes next.
 */
static void test_errors_in_a_row(void)
{
    uint8_t data[16];
    uint8_t i;
    card_t  *card = find_card(RC522_CARD_NTAG213, 7U);

    for (i = 0U; i < 4U; i++)
    {
        /* The first read is one exchange. After an error the card, which is awake, has to be
           called twice and picked in two parts. */
        flip_answer = exchanges + ((i == 0U) ? 1U : 5U);
        TEST_ASSERT_EQUAL(RC522_ERR_CARD, rc522_read(&reader, 0U, data, 16U));
        TEST_ASSERT_EQUAL_UINT32(flip_answer, exchanges);
    }

    TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read(&reader, 0U, data, 16U));
    check_range(card, 0U, data, 16U);
}

/*****************************************************************************************************/
/**
 * @brief A number that never ends is an error, and is not written past its place.
 */
static void test_a_number_that_never_ends(void)
{
    static rc522_priv_t before;

    put_card(0U, RC522_CARD_OTHER, 10U)->endless = true;
    init_reader();
    before = reader.priv;
    TEST_ASSERT_EQUAL(RC522_ERR_CARD, rc522_find(&reader));
    TEST_ASSERT_EQUAL_UINT8(9U, reader.data.uid_len);
    TEST_ASSERT_EQUAL_HEX8(0U, reader.data.sak);
    TEST_ASSERT_EQUAL_PTR(before.hspi, reader.priv.hspi);
}

/*****************************************************************************************************/
/**
 * @brief A transfer that fails, at any place: told, and the next try works.
 */
static void test_a_failed_transfer(void)
{
    static const rc522_card_t kinds[] = { RC522_CARD_CLASSIC_1K, RC522_CARD_NTAG215 };
    uint8_t                   data[40];
    uint8_t                   i;
    uint32_t                  at;
    bool                      done;

    /* Bare metal asks the reader too often to count. */
    for (i = 0U; rtos && (i < 2U); i++)
    {
        done = false;

        for (at = 1U; !done; at++)
        {
            (void)put_card(0U, kinds[i], 7U);
            init_reader();
            transfers     = 0U;
            fail_transfer = at;

            if (find_read_write(data) == RC522_ERR_NONE)
            {
                TEST_ASSERT_TRUE(transfers < at);
                done = true;
            }
            else
            {
                TEST_ASSERT_EQUAL_UINT32(at, transfers);
                TEST_ASSERT_EQUAL(RC522_ERR_SPI, rc522_process(&reader));

                if ((reader.priv.link == 0U) && (rc522_find(&reader) != RC522_ERR_NONE))
                {
                    TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_find(&reader));
                }
                TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read(&reader, 5U, data, 40U));
                check_range(&cards[0], 5U, data, 40U);
            }

            breaks        = 0U; /* A transfer that failed may cut an answer short. */
            fail_transfer = 0U;
        }

        TEST_ASSERT_TRUE(at > 100U);
    }

    chip.selected = false;
}

/*****************************************************************************************************/
/**
 * @brief A card that leaves, at any step: told in good time, and found again when it is back.
 */
static void test_a_card_that_leaves(void)
{
    rc522_card_t kind;
    uint8_t      data[40];
    uint32_t     at;
    rc522_err_t  err;
    uint64_t     start;

    for (kind = RC522_CARD_CLASSIC_1K; kind <= RC522_CARD_NTAG213; kind++)
    {
        err = RC522_ERR_NO_CARD;

        for (at = 1U; err != RC522_ERR_NONE; at++)
        {
            (void)put_card(0U, kind, 7U);
            init_reader();
            exchanges = 0U;
            leave_at  = at;
            start     = now;

            err = find_read_write(data);
            TEST_ASSERT_TRUE((err == RC522_ERR_NO_CARD) || (err == RC522_ERR_NONE));
            TEST_ASSERT_TRUE((now - start) < (250U * MS));

            leave_at = 0U;
            if (err == RC522_ERR_NO_CARD)
            {
                TEST_ASSERT_EQUAL(RC522_ERR_NO_CARD, rc522_find(&reader));
                fall_asleep(&cards[0]);
                put_back(&cards[0]);
                TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_find(&reader));
                TEST_ASSERT_EQUAL(kind, reader.data.card);
                TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read(&reader, 5U, data, 40U));
            }
        }

        TEST_ASSERT_TRUE(at > 8U);
    }
}

/*****************************************************************************************************/
/**
 * @brief A reader that never comes to an end is given up on.
 */
static void test_a_reader_that_hangs(void)
{
    uint64_t start;

    (void)find_card(RC522_CARD_CLASSIC_1K, 4U);
    chip.stuck = true;
    start      = now;
    TEST_ASSERT_EQUAL(RC522_ERR_TIMEOUT, rc522_find(&reader));
    TEST_ASSERT_TRUE((now - start) >= (30U * MS));
    TEST_ASSERT_TRUE((now - start) < (60U * MS));

    chip.stuck = false;
    TEST_ASSERT_EQUAL(RC522_ERR_NO_CARD, rc522_find(&reader));
    TEST_ASSERT_EQUAL(RC522_ERR_NO_CARD, rc522_find(&reader));
}

/*****************************************************************************************************/
/**
 * @brief A reader that was pulled out is told, and never as a card.
 */
static void test_a_reader_pulled_out(void)
{
    uint8_t data[16];
    uint8_t line;

    for (line = 0U; line < 2U; line++)
    {
        chip.present = true;
        (void)find_card(RC522_CARD_CLASSIC_1K, 4U);
        chip.present = false;
        chip.line    = (line == 0U) ? 0x00U : 0xFFU;

        TEST_ASSERT_EQUAL((line == 0U) ? RC522_ERR_TIMEOUT : RC522_ERR_CARD,
                          rc522_read(&reader, 0U, data, 16U));
        TEST_ASSERT_NOT_EQUAL(RC522_ERR_NONE, rc522_find(&reader));
        TEST_ASSERT_NOT_EQUAL(RC522_ERR_NONE, rc522_find(&reader));
        chip_reset();
    }
}

/*****************************************************************************************************/
/**
 * @brief A reader whose power failed for a moment has lost its settings, and gets them again.
 */
static void test_a_dip_of_the_power(void)
{
    uint8_t data[16];
    card_t  *card = find_card(RC522_CARD_CLASSIC_1K, 4U);

    TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read(&reader, 0U, data, 16U));
    chip_reset();
    now += 20U * MS;

    /* The field goes on with the first call, and the card needs a while in it. */
    (void)rc522_find(&reader);
    now += 10U * MS;
    TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_find(&reader));
    TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read(&reader, 0U, data, 16U));
    check_range(card, 0U, data, 16U);
}

/*****************************************************************************************************/
/**
 * @brief Run a job to its end without waiting in it.
 */
static rc522_err_t run_job(void)
{
    rc522_err_t err;
    uint32_t    waited = pauses;
    uint32_t    passes = 0U;
    uint64_t    start;

    do
    {
        start = now;
        err   = rc522_process(&reader);
        TEST_ASSERT_TRUE_MESSAGE((now - start) < 300U, "process() took long");
        now += 50U;
        passes++;
        TEST_ASSERT_TRUE(passes < 100000U);
    }
    while (err == RC522_ERR_BUSY);

    TEST_ASSERT_EQUAL_UINT32(waited, pauses);
    TEST_ASSERT_TRUE(passes > 1U);
    TEST_ASSERT_EQUAL(err, rc522_process(&reader));

    return err;
}

/*****************************************************************************************************/
/**
 * @brief Every call as a job that process() moves on, and all others refused meanwhile.
 */
static void test_jobs(void)
{
    static const uint8_t key[6]   = { 0 };
    uint8_t              data[60] = { 0 };
    uint8_t              more[16] = { 0 };
    uint8_t              job;
    card_t               *card = put_card(0U, RC522_CARD_CLASSIC_1K, 4U);
    rc522_err_t          err;

    init_reader();

    for (job = 0U; job < 6U; job++)
    {
        switch (job)
        {
            case 0U: err = rc522_find_nb(&reader); break;
            case 1U: err = rc522_read_nb(&reader, 7U, data, 60U); break;
            case 2U: err = rc522_write_nb(&reader, 300U, data, 60U); break;
            case 3U: err = rc522_read_block_nb(&reader, 9U, more); break;
            case 4U: err = rc522_write_block_nb(&reader, 10U, more); break;
            default: err = rc522_find_nb(&reader); break;
        }
        TEST_ASSERT_EQUAL(RC522_ERR_NONE, err);
        TEST_ASSERT_EQUAL(RC522_ERR_BUSY, rc522_process(&reader));

        TEST_ASSERT_EQUAL(RC522_ERR_BUSY, rc522_find(&reader));
        TEST_ASSERT_EQUAL(RC522_ERR_BUSY, rc522_find_nb(&reader));
        TEST_ASSERT_EQUAL(RC522_ERR_BUSY, rc522_read(&reader, 0U, more, 1U));
        TEST_ASSERT_EQUAL(RC522_ERR_BUSY, rc522_write_nb(&reader, 0U, more, 1U));
        TEST_ASSERT_EQUAL(RC522_ERR_BUSY, rc522_read_block(&reader, 4U, more));
        TEST_ASSERT_EQUAL(RC522_ERR_BUSY, rc522_write_block_nb(&reader, 4U, more));
        TEST_ASSERT_EQUAL(RC522_ERR_BUSY, rc522_set_key(&reader, RC522_KEY_A, key));
        TEST_ASSERT_EQUAL(RC522_ERR_BUSY, rc522_set_password(&reader, key));

        TEST_ASSERT_EQUAL((job == 5U) ? RC522_ERR_NO_CARD : RC522_ERR_NONE, run_job());
    }

    check_range(card, 7U, data, 60U);
    check_range(card, 300U, data, 60U);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(card->memory[9], more, 16U);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(card->memory[10], more, 16U);
}

/*****************************************************************************************************/
/**
 * @brief A loop that comes back late finds the answers, and does not take them for a timeout.
 */
static void test_a_slow_loop(void)
{
    uint8_t     data[60];
    card_t      *card = put_card(0U, RC522_CARD_CLASSIC_1K, 4U);
    rc522_err_t err;
    uint8_t     i;

    init_reader();

    for (i = 0U; i < 2U; i++)
    {
        err = (i == 0U) ? rc522_find_nb(&reader) : rc522_read_nb(&reader, 0U, data, 60U);
        TEST_ASSERT_EQUAL(RC522_ERR_NONE, err);

        do
        {
            now += 500U * MS;
            err  = rc522_process(&reader);
        }
        while (err == RC522_ERR_BUSY);

        TEST_ASSERT_EQUAL(RC522_ERR_NONE, err);
    }

    check_range(card, 0U, data, 60U);
}

/*****************************************************************************************************/
/**
 * @brief The calls that wait pause between their questions, and a look takes a few ms.
 */
static void test_the_wait_pauses(void)
{
    uint64_t start;

    init_reader();
    pauses = 0U;
    start  = now;
    TEST_ASSERT_EQUAL(RC522_ERR_NO_CARD, rc522_find(&reader));
    TEST_ASSERT_TRUE(pauses > 0U);
    TEST_ASSERT_TRUE((now - start) < (4U * MS));
}

/*****************************************************************************************************/
/**
 * @brief The tick may run over in the middle of a job.
 */
static void test_the_tick_runs_over(void)
{
    uint8_t data[60];
    card_t  *card;

    now = ((uint64_t)0xFFFFFFFFU * MS) - (30U * MS);
    memset(&chip.field_off, 0, sizeof(chip.field_off));
    card = find_card(RC522_CARD_CLASSIC_1K, 4U);
    TEST_ASSERT_EQUAL(RC522_ERR_NONE, rc522_read(&reader, 0U, data, 60U));
    check_range(card, 0U, data, 60U);
    TEST_ASSERT_TRUE(now > ((uint64_t)0xFFFFFFFFU * MS));
}

/*****************************************************************************************************/
/**
 * @brief A NULL is a bug of the caller, and lands in assert_param.
 */
static void test_null_pointers_are_caught_by_assert(void)
{
    static uint8_t data[16];
    volatile int   i;

    init_reader();
    assert_expected = true;

    for (i = 0; i < NULL_CALLS; i++)
    {
        if (setjmp(assert_jump) == 0)
        {
            switch (i)
            {
                case 0: (void)rc522_init(NULL, &hspi, &port, GPIO_PIN_4); break;
                case 1: (void)rc522_init(&reader, NULL, &port, GPIO_PIN_4); break;
                case 2: (void)rc522_init(&reader, &hspi, NULL, GPIO_PIN_4); break;
                case 3: (void)rc522_set_key(NULL, RC522_KEY_A, data); break;
                case 4: (void)rc522_set_key(&reader, RC522_KEY_A, NULL); break;
                case 5: (void)rc522_set_password(NULL, data); break;
                case 6: (void)rc522_find(NULL); break;
                case 7: (void)rc522_read(NULL, 0U, data, 1U); break;
                case 8: (void)rc522_read(&reader, 0U, NULL, 1U); break;
                case 9: (void)rc522_write(NULL, 0U, data, 1U); break;
                case 10: (void)rc522_write(&reader, 0U, NULL, 1U); break;
                case 11: (void)rc522_read_block(&reader, 0U, NULL); break;
                case 12: (void)rc522_write_block(&reader, 0U, NULL); break;
                case 13: (void)rc522_process(NULL); break;
                case 14: (void)rc522_read_block(NULL, 0U, data); break;
                default: (void)rc522_write_block(NULL, 0U, data); break;
            }

            TEST_FAIL_MESSAGE("a NULL went through");
        }
    }

    TEST_ASSERT_EQUAL_UINT32(NULL_CALLS, asserts);
}

/*
 * ****************************************************************************************************
 * Main
 * ****************************************************************************************************
*/

int main(void)
{
    uint8_t i;

    UNITY_BEGIN();

    for (i = 0U; i < 2U; i++)
    {
        rtos = (i == 0U);
        RUN_TEST(test_init);
        RUN_TEST(test_init_refuses_a_wrong_spi);
        RUN_TEST(test_init_finds_no_reader);
        RUN_TEST(test_init_waits_for_a_slow_reader);
        RUN_TEST(test_init_reports_a_failed_transfer);
        RUN_TEST(test_init_wakes_what_lies_there);
        RUN_TEST(test_finds_every_kind);
        RUN_TEST(test_tells_a_card_by_its_sak);
        RUN_TEST(test_a_relative_is_an_ultralight);
        RUN_TEST(test_finds_a_card_once);
        RUN_TEST(test_another_card_in_its_place);
        RUN_TEST(test_two_cards_that_differ_in_a_bit);
        RUN_TEST(test_many_cards_at_once);
        RUN_TEST(test_reads_one_of_two);
        RUN_TEST(test_reads_every_byte);
        RUN_TEST(test_writes_only_what_is_meant);
        RUN_TEST(test_refuses_what_is_not_there);
        RUN_TEST(test_no_card_to_read);
        RUN_TEST(test_blocks_by_number);
        RUN_TEST(test_changes_the_keys);
        RUN_TEST(test_a_wrong_key);
        RUN_TEST(test_opens_a_sector_once);
        RUN_TEST(test_a_password);
        RUN_TEST(test_a_password_and_other_cards);
        RUN_TEST(test_a_refusal);
        RUN_TEST(test_a_lost_bit);
        RUN_TEST(test_an_answer_of_another_length);
        RUN_TEST(test_every_bit_of_an_answer);
        RUN_TEST(test_errors_in_a_row);
        RUN_TEST(test_a_number_that_never_ends);
        RUN_TEST(test_a_failed_transfer);
        RUN_TEST(test_a_card_that_leaves);
        RUN_TEST(test_a_reader_that_hangs);
        RUN_TEST(test_a_reader_pulled_out);
        RUN_TEST(test_a_dip_of_the_power);
        RUN_TEST(test_jobs);
        RUN_TEST(test_a_slow_loop);
        RUN_TEST(test_the_wait_pauses);
        RUN_TEST(test_the_tick_runs_over);
        RUN_TEST(test_null_pointers_are_caught_by_assert);
    }

    return UNITY_END();
}
