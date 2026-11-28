/* Altair 8800 hardware and ASR-33 terminal. GPL-2.0-or-later.
 * CPU: adapted MIT-licensed GunshipPenguin/lib8080 (see core/LICENSE.lib8080).
 * SIO protocol checked against wixette/8800-simulator/js/sio.js.
 * Only one machine runs at once. RAM, RX queue and scrollback all borrow
 * existing mempool storage; no additional machine-sized arrays are used.
 */
#include "plugin.h"
#include "../core/mempool.h"
#include "altair_hw.h"

struct altair_machine altair;

#define TTY ((char *)le_fb)
#define RX  (le_rom)

static void terminal_lf(void)
{
    if (altair.tty_row + 1 < ALTAIR_TTY_ROWS)
        altair.tty_row++;
    else {
        rb->memmove(TTY, TTY + ALTAIR_TTY_COLS,
                    (ALTAIR_TTY_ROWS - 1) * ALTAIR_TTY_COLS);
        rb->memset(TTY + (ALTAIR_TTY_ROWS - 1) * ALTAIR_TTY_COLS,
                   ' ', ALTAIR_TTY_COLS);
    }
}

static void terminal_put(unsigned int value)
{
    unsigned char ch = value & 0x7f;
    if (ch == '\r')
        altair.tty_col = 0;
    else if (ch == '\n')
        terminal_lf();
    else if (ch == '\b' || ch == 0x7f) {
        if (altair.tty_col > 0)
            altair.tty_col--;
    }
    else if (ch == '\t') {
        do {
            terminal_put(' ');
        } while (altair.tty_col % 8 != 0);
    }
    else if (ch >= ' ') {
        if (altair.tty_col >= ALTAIR_TTY_COLS) {
            altair.tty_col = 0;
            terminal_lf();
        }
        TTY[altair.tty_row * ALTAIR_TTY_COLS + altair.tty_col++] = ch;
    }
}

static unsigned int port_in(struct i8080 *cpu, unsigned int port)
{
    unsigned int value;
    (void)cpu;
    port &= 0xff;
    switch (port) {
    case 0x00: /* 88-SIO: bit 0 clear = RX ready, bit 7 clear = TX ready. */
        value = altair.rx_count ? 0 : 1;
        break;
    case 0x10: /* 88-2SIO: bit 0 RX ready, bit 1 TX ready. */
        value = 2 | (altair.rx_count ? 1 : 0);
        break;
    case 0x01:
    case 0x11:
        value = 0;
        if (altair.rx_count) {
            value = RX[altair.rx_head];
            altair.rx_head = (altair.rx_head + 1) % ALTAIR_RX_SIZE;
            altair.rx_count--;
        }
        break;
    case 0xff: /* Altair sense switches are A15..A8, not A7..A0. */
        value = altair.switches >> 8;
        break;
    default:
        value = 0xff; /* Unconnected input bus. */
        break;
    }
    altair.io_valid = true;
    altair.io_port = port;
    altair.io_data = value;
    altair.io_write = false;
    return value;
}

static void port_out(struct i8080 *cpu, unsigned int port, unsigned int value)
{
    (void)cpu;
    port &= 0xff;
    value &= 0xff;
    altair.io_valid = true;
    altair.io_port = port;
    altair.io_data = value;
    altair.io_write = true;
    if (port == 0x01 || port == 0x11)
        terminal_put(value);
    else if (port == 0xff)
        altair.output = value;
    /* Control writes are accepted; there is no host-side blocking device. */
}

void altair_clear_terminal(void)
{
    rb->memset(TTY, ' ', ALTAIR_TTY_COLS * ALTAIR_TTY_ROWS);
    altair.tty_row = 0;
    altair.tty_col = 0;
}

void altair_reset_cpu(void)
{
    i8080_reset(&altair.cpu);
    altair.cpu.memory = (char *)le_ram;
    altair.cpu.input_handler = port_in;
    altair.cpu.output_handler = port_out;
    altair.running = false;
    altair.address = 0;
    altair.data = le_ram[0];
    altair.output = 0;
    altair.io_port = 0;
    altair.io_data = 0;
    altair.io_write = false;
    altair.io_valid = false;
    altair.rx_head = 0;
    altair.rx_count = 0;
    altair.instructions = 0;
}

void altair_init(void)
{
    rb->memset(&altair, 0, sizeof(altair));
    le_ram_clear();
    altair.cpu.memsize = LE_RAM_SIZE;
    altair_reset_cpu();
    altair_clear_terminal();
}

uint8_t altair_peek(uint16_t address)
{
    return address < altair.cpu.memsize ? le_ram[address] : 0xff;
}

void altair_examine(bool next)
{
    altair.running = false;
    altair.address = next ? (uint16_t)(altair.address + 1) : altair.switches;
    altair.cpu.PC = altair.address;
    altair.cpu.halted = 0;
    altair.data = altair_peek(altair.address);
}

void altair_deposit(bool next)
{
    altair.running = false;
    if (next)
        altair.address = (uint16_t)(altair.address + 1);
    if (altair.address < altair.cpu.memsize)
        le_ram[altair.address] = altair.switches & 0xff;
    altair.data = altair_peek(altair.address);
}

void altair_step(void)
{
    if (altair.cpu.halted) {
        altair.running = false;
        return;
    }
    altair.address = altair.cpu.PC;
    altair.data = altair_peek(altair.address);
    i8080_step(&altair.cpu);
    altair.instructions++;
    if (altair.cpu.halted)
        altair.running = false;
}

void altair_run_cycles(unsigned int cycles)
{
    unsigned int start = altair.cpu.cyc;
    while (altair.running && altair.cpu.cyc - start < cycles)
        altair_step();
}

bool altair_receive(const char *text, unsigned int length)
{
    unsigned int i;
    if (length > ALTAIR_RX_SIZE - altair.rx_count)
        return false;
    for (i = 0; i < length; i++) {
        unsigned int tail = (altair.rx_head + altair.rx_count) % ALTAIR_RX_SIZE;
        RX[tail] = (unsigned char)text[i];
        altair.rx_count++;
    }
    return true;
}

const char *altair_terminal_line(unsigned int row)
{
    if (row >= ALTAIR_TTY_ROWS)
        row = ALTAIR_TTY_ROWS - 1;
    return TTY + row * ALTAIR_TTY_COLS;
}

void altair_demo(bool echo)
{
    /* The delay is emulated 8080 code, not a host sleep or animation. */
    static const unsigned char lights[] = {
        0x3e, 0x01,             /* 0000: MVI A,1 */
        0xd3, 0xff,             /* 0002: OUT FF */
        0x07, 0x47,             /* 0004: RLC / MOV B,A */
        0x11, 0x00, 0x20,       /* 0006: LXI D,2000 */
        0x1b, 0x7a, 0xb3,       /* 0009: DCX D / MOV A,D / ORA E */
        0xc2, 0x09, 0x00,       /* 000C: JNZ 0009 */
        0x78, 0xc3, 0x02, 0x00  /* 000F: MOV A,B / JMP 0002 */
    };
    static const unsigned char senses[] = {
        0xdb, 0xff, 0xd3, 0xff, 0xc3, 0x00, 0x00
    };
    altair_init();
    if (echo)
        rb->memcpy(le_ram, senses, sizeof(senses));
    else
        rb->memcpy(le_ram, lights, sizeof(lights));
    altair.data = le_ram[0];
}

bool altair_load_binary(const char *path, uint16_t address,
                       unsigned int ram_size)
{
    int fd;
    off_t size;
    ssize_t bytes;
    if (ram_size == 0 || ram_size > LE_RAM_SIZE || address >= ram_size)
        return false;
    fd = rb->open(path, O_RDONLY);
    if (fd < 0)
        return false;
    size = rb->ffilesize(fd);
    if (size <= 0 || size > (off_t)(ram_size - address)) {
        rb->close(fd);
        return false;
    }
    /* Load only after validation. A failed read leaves a stopped machine. */
    altair.running = false;
    le_ram_clear();
    bytes = rb->read(fd, le_ram + address, (size_t)size);
    rb->close(fd);
    if (bytes != size) {
        le_ram_clear();
        altair_reset_cpu();
        return false;
    }
    altair.cpu.memsize = ram_size;
    altair_reset_cpu();
    altair.cpu.PC = address;
    altair.address = address;
    altair.data = le_ram[address];
    altair_clear_terminal();
    return true;
}
