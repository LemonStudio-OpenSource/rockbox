/* Altair 8800 integration for Lemon Computer Emulator. GPL-2.0-or-later. */
#ifndef LEMON_ALTAIR_HW_H
#define LEMON_ALTAIR_HW_H

#include <stdbool.h>
#include <stdint.h>
#include "../core/i8080.h"

/* Storage is borrowed from le_fb and le_rom, never allocated per machine. */
#define ALTAIR_TTY_COLS 72
#define ALTAIR_TTY_ROWS 64
#define ALTAIR_RX_SIZE 256

struct altair_machine {
    struct i8080 cpu;
    uint16_t switches;
    uint16_t address;
    uint8_t data;
    uint8_t output;
    uint8_t io_port;
    uint8_t io_data;
    bool io_write;
    bool io_valid;
    bool running;
    unsigned int rx_head;
    unsigned int rx_count;
    unsigned int tty_row;
    unsigned int tty_col;
    uint32_t instructions;
};

extern struct altair_machine altair;

void altair_init(void);
void altair_reset_cpu(void); /* RESET preserves RAM and the switch word. */
void altair_clear_terminal(void);
void altair_demo(bool echo);
void altair_step(void);
void altair_run_cycles(unsigned int cycles);
void altair_examine(bool next);
void altair_deposit(bool next);
uint8_t altair_peek(uint16_t address);
bool altair_receive(const char *text, unsigned int length);
const char *altair_terminal_line(unsigned int row);

/* Exact, bounded raw binary loader: destination must fit installed RAM. */
bool altair_load_binary(const char *path, uint16_t address,
                       unsigned int ram_size);

#endif
