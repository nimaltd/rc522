# 💳 rc522

[![CI](https://github.com/nimaltd/rc522/actions/workflows/ci.yml/badge.svg)](https://github.com/nimaltd/rc522/actions/workflows/ci.yml)
[![Stars](https://img.shields.io/github/stars/nimaltd/rc522?style=social)](https://github.com/nimaltd/rc522)
[![License](https://img.shields.io/badge/license-Apache--2.0-blue)](LICENSE.md)

A driver for the RC522 card reader, the MFRC522 on the blue boards, written in C for the STM32 HAL.

It finds RFID and NFC cards, tells what they are, and reads and writes their memory over SPI. It works on any STM32 family, bare metal or with FreeRTOS or ThreadX.

---

## ✨ What you get

- `rc522_find()` gives each card once, with its number and its kind. A card that stays on the reader is not reported again, and two cards at once come one after the other
- `rc522_read()` and `rc522_write()` see a card as one row of bytes from address 0. Blocks, sectors, pages and keys are the library's work, and the same two lines work on every card
- A write can never hit the blocks with a card's keys, and changes no byte that you did not name
- Keys for MIFARE Classic cards, and passwords for NTAG cards
- A wrong key, a card that was taken away and a card that says no are three errors, not one
- Every call also as a job that never waits, for a main loop with other work
- No configuration file. There is nothing to set
- Small: 4 KB of flash on a Cortex-M0, and 92 bytes of RAM for each reader
- Unit tested on every commit, against a reader and cards of the tests' own

### The cards

| Card | How it is sold | Bytes for you |
|---|---|---|
| MIFARE Classic 1K | The white card and the blue key fob that come with the reader | 752 |
| MIFARE Classic 4K | White cards | 3440 |
| MIFARE Classic Mini | Rare | 224 |
| MIFARE Ultralight | Paper tickets | 48 |
| NTAG213, NTAG215, NTAG216 | NFC stickers and tags, for phones too | 144, 504, 888 |
| Every other card of ISO 14443 A | DESFire, bank cards, phones | Its number only |

The chip itself cannot do ISO 14443 B, which some identity cards use, nor FeliCa, nor the 125 kHz cards. No program changes that. For the first two there is [pn532](https://github.com/nimaltd/pn532), with the same calls, for the reader of that name.

---

## 📁 Layout

```
src/    rc522.h, rc522.c, rc522_version.h
test/   host unit tests, run on a PC
```

Installed into a project, the code keeps its `src/` folder, with the README, changelog and licence files around it. There is no `test/`: the section below about the tests refers to this repository, not to an installed copy.

`rc522_version.h` is for code that needs to know the version: `#if RC522_VERSION >= RC522_VERSION_OF(1, 0, 0)`, or `RC522_VERSION_STRING` to print it.

---

## ⚙️ Installing it

[libNIMA](https://github.com/nimaltd/libNIMA) copies the library into your project and adds it to your CMake, STM32CubeIDE, Keil, IAR or Makefile project for you. Your project file is backed up first.

Get it once per machine from [its releases page](https://github.com/nimaltd/libNIMA/releases/latest): the installer for Windows, macOS or Linux, which puts the `libnima` command on your PATH as well.

Then, from the root of your STM32 project:

```bash
libnima nimaltd/rc522
```

rc522 waits through [osal](https://github.com/nimaltd/osal), so libNIMA puts that in first, and asks for its folder like any library. If it is in your project already, it is kept, and nothing is asked.

### From a downloaded zip

Downloaded this repository with **Code**, **Download ZIP**? Give libNIMA the zip in place of `nimaltd/rc522`, with no need to unpack it:

```bash
libnima D:/Downloads/rc522-main.zip
```

Only the files the library needs are copied into your project, and the zip is left alone. An unpacked folder works the same way. On a machine with no internet, give it osal's as well, so it does not try to fetch it: `libnima D:/Downloads/rc522-main.zip D:/Downloads/osal-main.zip`. [libNIMA's README](https://github.com/nimaltd/libNIMA#using-it) has every option, and how to install on a machine with no internet at all.

### Updating, and pinning a version

Run the same command again, and the code is replaced. osal is updated only when rc522 needs a newer one, and your setting in `osal_config.h` is kept.

By default you get the newest code on `main`. To hold a project on one version, add `--ref` with a commit:

```bash
libnima nimaltd/rc522 --ref c7f3b75
```

### Or copy the files in by hand

1. Copy `src/rc522.h` and `src/rc522_version.h` into your project's `Core/Inc`
2. Copy `src/rc522.c` into your project's `Core/Src`
3. Copy every header in the `src` folder of [osal](https://github.com/nimaltd/osal) into `Core/Inc`

### Or add the whole repository to a CMake build

If you keep this repository as a submodule rather than installing it:

```cmake
add_subdirectory(osal)     # rc522 needs it, and links it for you
add_subdirectory(rc522)
target_link_libraries(${CMAKE_PROJECT_NAME} nimaltd::rc522)
```

`target_link_libraries` has no `PRIVATE` on purpose. CubeMX links your application without one, and CMake refuses to mix the two forms on one target. The RTOS setting comes from `osal/src/osal_config.h`, beside `osal.h`.

The target is INTERFACE, the same kind `libnima` writes: the sources compile as part of your own target, so they find `main.h` and the HAL with your include paths and defines.

---

## 🔌 Wiring and CubeMX

| Reader pin | Goes to |
|---|---|
| 3.3V | 3.3 V. **Not 5 V**, which ends the chip |
| GND | Ground |
| RST | 3.3 V |
| SDA | Any free pin, the chip select. On this board it is no I2C pin |
| SCK | SPI SCK |
| MOSI | SPI MOSI |
| MISO | SPI MISO |
| IRQ | Nothing |

In CubeMX:

1. **SPI**, Full-Duplex Master, Motorola, **8 Bits**, MSB First, **CPOL Low** and **CPHA 1 Edge**, NSS by software
2. The prescaler so that the baud rate is 10 MBits/s or less. With wires of 20 cm, start at 1 to 5
3. A **GPIO_Output** for the chip select, output level **High**, with the label `RC522_CS`
4. On an H5, H7, U5 or another family that has it: **Master Keep Io State** at Enable, so that SCK does not float between two transfers

No interrupt, no DMA and no timer is needed. Other chips can share the SPI, each with a chip select pin of its own.

RST may also go to a pin that CubeMX sets high. The library resets the chip over SPI.

---

## 🚀 Getting started

```c
#include "rc522.h"

rc522_t reader;

int main(void)
{
    /* ... HAL init, MX_GPIO_Init(), MX_SPI1_Init() ... */

    rc522_init(&reader, &hspi1, RC522_CS_GPIO_Port, RC522_CS_Pin);

    while (1)
    {
        if (rc522_find(&reader) == RC522_ERR_NONE)
        {
            show(reader.data.uid, reader.data.uid_len);
        }

        HAL_Delay(50);
    }
}
```

Every call returns `RC522_ERR_NONE` when it worked, which is 0. So check for it by name: `if (rc522_find(...))` would mean "if it failed".

`rc522_find()` looks once and returns: `RC522_ERR_NO_CARD` when nothing new is there. Without a card that takes 1 to 4 ms. A card is found once, and again after a call that did not see it, so it has to leave the reader first. With `HAL_Delay(50)` that is 50 ms.

What it found is in `reader.data`:

| Member | Is |
|---|---|
| `uid`, `uid_len` | The card's number: 4, 7 or 10 bytes |
| `card` | What it is: `RC522_CARD_CLASSIC_1K`, `RC522_CARD_NTAG213` and so on, or `RC522_CARD_OTHER` |
| `size` | The bytes `rc522_read()` and `rc522_write()` reach, 0 for `RC522_CARD_OTHER` |

> **A card's number is no secret.** Anyone who has held the card can read it, and cards that take any number are cheap. For a door, put a key of your own on the card and something only you know behind it. A MIFARE Classic's key can be broken too, by someone with the card and a computer. A phone gives another number each time.

### Reading and writing

Address 0 is the first byte that is yours, and the last is `reader.data.size - 1`:

```c
typedef struct
{
    uint32_t number;
    uint32_t credit;

} ticket_t;

ticket_t ticket = { .number = 1234, .credit = 2500 };

rc522_write(&reader, 0, &ticket, sizeof(ticket));
rc522_read(&reader, 0, &ticket, sizeof(ticket));
```

This is the same for each kind of card. A length that is no whole block is fine: the library reads the rest of the block first, and writes it back as it was.

A write goes block by block. If the card is pulled away in the middle, some blocks are new and some are not, so put a check sum over what matters.

After any error the next call wakes the card up again by itself. After `RC522_ERR_NO_CARD` it is gone, and `rc522_find()` has to find it first.

A Classic is good for 200 000 writes to a block, an NTAG for 100 000 to a page, and an Ultralight for 10 000.

### Keys

Each sector of a MIFARE Classic opens with one of two keys. A new card has six bytes of `0xFF` for both, and so has the library after `rc522_init()`. For other cards:

```c
static const uint8_t key[RC522_KEY_SIZE] = { 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6 };

rc522_set_key(&reader, RC522_KEY_A, key);
```

It is used from the next read or write on, for every sector, until you set another. With a wrong one they return `RC522_ERR_KEY`.

To put a key of your own on a card, write the block that holds it, the last of its sector:

```c
static const uint8_t trailer[RC522_BLOCK_SIZE] = {
    0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6,     /* key A                       */
    0xFF, 0x07, 0x80, 0x00,                 /* who may do what, as it came */
    0xB1, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6,     /* key B                       */
};

rc522_write_block(&reader, 7, trailer);     /* sector 1: blocks 4 to 7     */
```

**Write the keys down first.** A sector whose key is lost stays closed for ever. The four bytes in the middle say what each key may do, and the card's datasheet has the table for them. As they came, key A may do everything and key B nothing. The library refuses a set that does not fit together, which would close the sector for ever too. It cannot know if one that does fit is what you want.

### Passwords

An NTAG has no keys, and everyone can write to it as it comes. It can have a password of 4 bytes from some page on. For a card that has one:

```c
static const uint8_t password[RC522_PASSWORD_SIZE] = { 0x12, 0x34, 0x56, 0x78 };

rc522_set_password(&reader, password);
```

It is given to every NTAG that is read or written after that, until `rc522_set_password(&reader, NULL)`. A card without one of its own has four bytes of `0xFF`, and says `RC522_ERR_KEY` to any other, so set it only for cards that have it.

Some cards are set to close for ever after a few wrong passwords (`AUTHLIM` in the datasheet). Do not try them out.

The password goes on a card with `rc522_write_block()`, into its last pages. The datasheet says which, as they are not the same on the three.

### Blocks by their number

`rc522_read_block()` and `rc522_write_block()` take the card's own number for a block, for what the other two keep away from: keys, passwords, lock bits. On a Classic a block has 16 bytes, on the others 4, where it is called a page.

| Card | Blocks | Yours |
|---|---|---|
| Mini, 1K, 4K | 20, 64, 256 | All but block 0, which is the maker's, and the last of each sector |
| Ultralight | 16 | 4 to 15 |
| NTAG213, 215, 216 | 45, 135, 231 | 4 to 39, 4 to 129, 4 to 225 |

A sector is 4 blocks, and 16 from block 128 on. Pages 2 and 3 of the small cards hold bits that can be set once and never cleared. Reading a block with keys gives zeros for key A: the card does not tell it.

`rc522_read_block()` wants room for 16 bytes with any card.

### Without waiting

Each call has a form that starts a job and returns at once. `rc522_process()` moves the job on, and says how it goes. Call it on every pass of your main loop:

```c
while (1)
{
    rc522_err_t err = rc522_process(&reader);

    if (err == RC522_ERR_NONE)
    {
        show(reader.data.uid, reader.data.uid_len);
    }

    if (err != RC522_ERR_BUSY)
    {
        rc522_find_nb(&reader);
    }

    /* The rest of your program. */
}
```

- `RC522_ERR_BUSY` while the job runs, then `RC522_ERR_NONE` or the error that ended it, until another job starts
- What `rc522_read_nb()` and `rc522_write_nb()` point to has to stay until the job has ended
- Any other call on the reader during a job returns `RC522_ERR_BUSY`, and does no harm to it

It does not matter how often you call it: a late call only makes the job end later. The longest call moves some 75 bytes over the SPI, which is about 0.2 ms at 5 MHz.

### Several readers

One handle and one chip select pin for each, and they can share the SPI:

```c
rc522_t in, out;

rc522_init(&in, &hspi1, CS1_GPIO_Port, CS1_Pin);
rc522_init(&out, &hspi1, CS2_GPIO_Port, CS2_Pin);
```

Keep them 10 cm apart, or their fields disturb each other.

### With an RTOS

Set `OSAL_RTOS` in your `osal_config.h`:

| Value | For |
|---|---|
| `OSAL_RTOS_NONE` | Bare metal, no RTOS |
| `OSAL_RTOS_CMSIS_V1` | FreeRTOS through CMSIS-RTOS v1, `cmsis_os.h` |
| `OSAL_RTOS_CMSIS_V2` | FreeRTOS through CMSIS-RTOS v2, `cmsis_os2.h` |
| `OSAL_RTOS_THREADX` | ThreadX, `tx_api.h` |

The calls that wait then sleep a tick at a time while the card works, and your other threads run.

Start the RTOS first. With one set, call every function from a thread, `rc522_init()` included, and never from `main()` before the kernel starts. Use a reader from one thread only, and everything on one SPI from one thread as well: the HAL refuses a second transfer while one runs, which you get as `RC522_ERR_SPI`, but two threads can both have their chip selected before either starts one.

---

## 🧰 API

| Function | What it does |
|---|---|
| `rc522_err_t rc522_init(rc522_t *handle, SPI_HandleTypeDef *hspi, GPIO_TypeDef *cs_port, uint16_t cs_pin)` | Set up one reader, and check that it answers. Takes about 13 ms |
| `rc522_err_t rc522_set_key(rc522_t *handle, rc522_key_t type, const uint8_t key[6])` | The key for Classic cards, `RC522_KEY_A` or `RC522_KEY_B` |
| `rc522_err_t rc522_set_password(rc522_t *handle, const uint8_t password[4])` | The password for NTAG cards, or `NULL` for none |
| `rc522_err_t rc522_find(rc522_t *handle)` | Look once for a card that was not there before |
| `rc522_err_t rc522_read(rc522_t *handle, uint16_t address, void *data, uint16_t len)` | Read from the bytes that are yours |
| `rc522_err_t rc522_write(rc522_t *handle, uint16_t address, const void *data, uint16_t len)` | Write to them |
| `rc522_err_t rc522_read_block(rc522_t *handle, uint8_t block, uint8_t data[16])` | Read one block by the card's number for it |
| `rc522_err_t rc522_write_block(rc522_t *handle, uint8_t block, const uint8_t *data)` | Write one: 16 bytes on a Classic, 4 on the others |
| `rc522_find_nb()`, `rc522_read_nb()`, `rc522_write_nb()`, `rc522_read_block_nb()`, `rc522_write_block_nb()` | The same five as a job. They return at once |
| `rc522_err_t rc522_process(rc522_t *handle)` | Move the job on, and say how it goes |

| Error | Means |
|---|---|
| `RC522_ERR_NONE` | Done, or a job was started |
| `RC522_ERR_INVALID` | No `rc522_init()`, an SPI set up wrong, or an address, a length or a block that the card does not have |
| `RC522_ERR_BUSY` | A job runs |
| `RC522_ERR_SPI` | The HAL refused a transfer, or timed it out |
| `RC522_ERR_NO_DEVICE` | The reader does not answer: not there, or wired wrong |
| `RC522_ERR_NO_CARD` | No new card, or the card was taken away |
| `RC522_ERR_CARD` | The card's answer came with a bit wrong, as at the edge of the field. Try again |
| `RC522_ERR_KEY` | The card did not take the key or the password |
| `RC522_ERR_REFUSED` | The card does not let this block be read or written |
| `RC522_ERR_TIMEOUT` | The reader did not come to an end: its power or a wire |

`data.sak` is the byte by which a card says what it is, and `info.version` is the reader's: `0x91` or `0x92` from NXP, anything else from a copy of the chip, which works as well.

None of the functions may be called from an interrupt.

A `NULL` pointer is a bug in the calling code, so it is not returned as an error: `assert_param()` stops at it, the way the HAL does. That needs **Enable Full Assert** in CubeMX (Project Manager, Code Generator), which defines `USE_FULL_ASSERT`. Turn it on while developing, and a `NULL` lands in `assert_failed()` with the file and line. Without it, nothing checks.

What is not in it: the chip's I2C and UART, its interrupt pin, sleep and antenna gain, the value blocks of a Classic with their add and subtract, the files of a DESFire, and the NDEF format in which a phone puts a link on a tag. `rc522_read()` gives the bytes of it.

---

## 🧪 Running the tests

The tests run on your PC, not on hardware. The HAL and osal are replaced by fakes, and the reader and the cards are made up. The reader has the datasheet's registers, FIFO, timer and flags. The cards hear it bit by bit: up to six of them answer over each other, they sleep after a halt and after an error, keep silent to a wrong key, and take the longest time their datasheets give. Every byte of every kind of card is read and written and compared, each bit of an answer is turned over in turn, the SPI fails at each transfer, and the card leaves at each step. You need cmake and any C compiler, nothing else: [Unity](https://github.com/ThrowTheSwitch/Unity) is vendored into `test/unity/`, so there is nothing to install.

One command does everything:

```bash
python test/run_tests.py
```

It configures, builds and runs the suite, then tells you plainly whether it passed. The RTOS is osal's, with its own tests. Add `--clean` to start from an empty build folder.

If you prefer doing it by hand:

```bash
cmake -S test -B test/build
cmake --build test/build
ctest --test-dir test/build --output-on-failure
```

---

## 🛠️ Troubleshooting

**`RC522_ERR_INVALID` from `rc522_init()`.** Look at the SPI in CubeMX: **8 Bits**, **CPOL Low** and **CPHA 1 Edge**. On many families CubeMX begins with 4 bits.

**`RC522_ERR_NO_DEVICE`.** MISO and MOSI the wrong way round, RST not at 3.3 V, or another chip select pin than the one given. The pin row of these boards comes loose, and has to be soldered.

**It answers, and finds no card.** `info.version` other than `0x91` and `0x92` is a copy, which may be weak: hold the card flat on the antenna. Then the supply: the field takes up to 100 mA for a moment, and a wire too thin or a weak 3.3 V is enough to stop it.

**`RC522_ERR_CARD` now and then.** The card is at the edge of the field, or metal is behind the antenna. Try again, or hold it closer.

**`RC522_ERR_KEY` on a card that was in use before.** Its keys were changed, as on hotel and transport cards. A tag that a phone wrote to has other keys as well.

**`RC522_ERR_KEY` on every NTAG.** A password is set, and the card has none. Call `rc522_set_password(&reader, NULL)`.

**The number is another one each time.** A phone, or a card that hides its own. The first byte is `0x08` then.

**`RC522_ERR_SPI`.** Another transfer on the same SPI was running, from another thread or an interrupt.

## 🤝 Contributing

Bug reports and pull requests are welcome. See [CONTRIBUTING.md](CONTRIBUTING.md) for the style rules and how to run the tests. Nothing to sign, just open a pull request.

---

## 💖 Support

I write these libraries in my own time and give them away, because good tools should be easy to get. If this one saved you an afternoon, there are two things that genuinely help:

**⭐ Star the repo.** It costs you one click, it helps other engineers find the library, and it is the main reason I keep going.

**☕ [Buy me a coffee on Ko-fi](https://ko-fi.com/nimaltd).** Any amount is a real motivation to keep writing, documenting and maintaining this work.

[![GitHub](https://img.shields.io/badge/GitHub-Follow-black?style=for-the-badge&logo=github)](https://github.com/NimaLTD)
[![YouTube](https://img.shields.io/badge/YouTube-Subscribe-red?style=for-the-badge&logo=youtube)](https://youtube.com/@nimaltd)
[![Instagram](https://img.shields.io/badge/Instagram-Follow-purple?style=for-the-badge&logo=instagram)](https://instagram.com/github.nimaltd)
[![LinkedIn](https://img.shields.io/badge/LinkedIn-Connect-blue?style=for-the-badge&logo=linkedin)](https://linkedin.com/in/nimaltd)
[![Email](https://img.shields.io/badge/Email-Contact-red?style=for-the-badge&logo=gmail)](mailto:nima.askari@gmail.com)
[![Ko-fi](https://img.shields.io/badge/Ko--fi-Support-orange?style=for-the-badge&logo=ko-fi)](https://ko-fi.com/nimaltd)

---

## 📜 License

Apache License 2.0. See [LICENSE.md](LICENSE.md).

You are free to use this in commercial and closed source products. What the license asks in return is that you keep the copyright notice and pass along the [NOTICE](NOTICE) file, so the credit travels with the code.

The test folder vendors [Unity](https://github.com/ThrowTheSwitch/Unity) under its own MIT license, kept in [test/unity/LICENSE.txt](test/unity/LICENSE.txt). It is only used for testing and is not part of what you flash to a device.
