/*
 *
 *      tty.c
 *      Teletype
 *
 *      2025/4/12 By MicroFish
 *      Based on GPL-3.0 open source agreement
 *      Copyright © 2020 ViudiraTech, based on the GPLv3 agreement.
 *
 */

#include "serial.h"
#include "spin_lock.h"
#include "stdint.h"
#include "stdlib.h"
#include "string.h"
#include "tty.h"
#include "video.h"

tty_device_t  boot_tty     = {TTY_DEVICE_ALL, 0};
tty_device_t *boot_tty_ptr = &boot_tty;

static char           tty_buff[TTY_BUF_SIZE] = {0};
static volatile char *tty_buff_ptr           = tty_buff;

/* 保护 tty 缓冲区的自旋锁 */
static spinlock_t tty_lock = {0, 0};

writer tty_writer = {
    .data    = 0,
    .handler = tty_writer_handler,
};

/* Obtain the tty device provided at startup */
tty_device_t *get_boot_tty(void)
{ return boot_tty_ptr; }

/* Directs character write operations to terminal output */
uint8_t tty_writer_handler(writer *writer, char c)
{
    (void)writer;
    tty_print_ch(c);
    return 1; // Always success? :(
}

/* Parse boot_tty string to tty_device_t */
tty_device_t parse_boot_tty_str(char *boot_tty_str)
{
    tty_device_t  tty_dev = {0, 0};
    parse_state_t state   = MET_NOTHING;

    char   type_str[16] = {0};
    char   port_str[16] = {0};
    char  *type_str_ptr = type_str;
    char  *port_str_ptr = port_str;
    char  *input_ptr    = boot_tty_str;
    char **write_ptr    = 0;

    /* Example: ttyS0, tty0 */
    while (*input_ptr) {
        switch (state) {
            case MET_NOTHING : {
                if (IS_ALPHA(*input_ptr)) {
                    state     = MET_TYPE;
                    write_ptr = &type_str_ptr;
                }
                break;
            }
            case MET_TYPE : {
                if ((uintptr_t)(*write_ptr - type_str) >= sizeof(type_str)) write_ptr = 0;
                write_ptr = &type_str_ptr;
                if (!IS_ALPHA(*input_ptr)) write_ptr = 0;
                if (IS_DIGIT(*input_ptr)) {
                    state     = MET_PORT;
                    write_ptr = &port_str_ptr;
                }
                break;
            }
            case MET_PORT : {
                if ((uintptr_t)(*write_ptr - port_str) >= sizeof(port_str)) write_ptr = 0;
                write_ptr = &port_str_ptr;
                if (!IS_DIGIT(*input_ptr)) write_ptr = 0;
                break;
            }
        }
        if (write_ptr) {
            **write_ptr = *input_ptr;
            (*write_ptr)++;
        }
        input_ptr++;
    }

    if (!strcmp(type_str, "tty")) {
        tty_dev.type = TTY_DEVICE_VGA;
    } else if (!strcmp(type_str, "ttyS")) {
        tty_dev.type = TTY_DEVICE_SERIAL;
    } else if (!strcmp(type_str, "all")) {
        tty_dev.type = TTY_DEVICE_ALL;
    } else {
        tty_dev.type = TTY_DEVICE_ALL;
    }
    tty_dev.port = atoi(port_str); // NOLINT(cert-err34-c)
    return tty_dev;
}

/* Output the buffer data to the specified device according to the configuration
 * (internal, caller must hold the tty lock)
 */
static void tty_buff_flush_unlocked(void)
{
    tty_buff_ptr              = tty_buff;
    tty_device_t *tty_device  = get_boot_tty();
    uint16_t      serial_port = 0;
    uint8_t       early_break = 0;

    for (int attempt = 0; attempt < 2 && !early_break; ++attempt) {
        early_break = 1;
        switch (tty_device->type) {
            case TTY_DEVICE_VGA :
                if (tty_device->port == 0) {
                    tty_buff[TTY_BUF_SIZE - 1] = '\0';
                    video_put_string(tty_buff);
                } else {
                    /* Bad port number */
                    early_break = 0;
                    boot_tty    = parse_boot_tty_str(TTY_DEFAULT_DEV);
                    tty_device  = &boot_tty;
                    continue;
                }
                break;
            case TTY_DEVICE_SERIAL :
                switch (tty_device->port) {
                    case 0 :
                        serial_port = SERIAL_PORT_1;
                        break;
                    case 1 :
                        serial_port = SERIAL_PORT_2;
                        break;
                    case 2 :
                        serial_port = SERIAL_PORT_3;
                        break;
                    case 3 :
                        serial_port = SERIAL_PORT_4;
                        break;
                    default :
                        /* Bad port number */
                        early_break = 0;
                        boot_tty    = parse_boot_tty_str(TTY_DEFAULT_DEV);
                        tty_device  = &boot_tty;
                        continue;
                        break;
                }
                while (*tty_buff_ptr != '\0') write_serial(serial_port, *tty_buff_ptr++);
                break;
            case TTY_DEVICE_ALL :
                if (tty_device->port == 0) {
                    tty_buff[TTY_BUF_SIZE - 1] = '\0';
                    video_put_string(tty_buff);
                } else {
                    /* Bad port number */
                    early_break = 0;
                    boot_tty    = parse_boot_tty_str(TTY_DEFAULT_DEV);
                    tty_device  = &boot_tty;
                    continue;
                }
                switch (tty_device->port) {
                    case 0 :
                        serial_port = SERIAL_PORT_1;
                        break;
                    case 1 :
                        serial_port = SERIAL_PORT_2;
                        break;
                    case 2 :
                        serial_port = SERIAL_PORT_3;
                        break;
                    case 3 :
                        serial_port = SERIAL_PORT_4;
                        break;
                    default :
                        /* Bad port number */
                        early_break = 0;
                        boot_tty    = parse_boot_tty_str(TTY_DEFAULT_DEV);
                        tty_device  = &boot_tty;
                        continue;
                        break;
                }
                while (*tty_buff_ptr != '\0') write_serial(serial_port, *tty_buff_ptr++);
                break;
            default :
                /* Unreachable */
                break;
        }
    }
    tty_buff_ptr = tty_buff;
    tty_buff[0]  = '\0';
}

/* Output the buffer data to the specified device (locked public API) */
void tty_buff_flush(void)
{
    spin_lock(&tty_lock);
    tty_buff_flush_unlocked();
    spin_unlock(&tty_lock);
}

/* Add character data to the teletype buffer */
static void tty_buff_add(const char ch)
{
    if (ch == '\0') return;
    *tty_buff_ptr++ = ch;

    if (tty_buff_ptr - tty_buff >= TTY_BUF_SIZE - 1 || ch == '\n') {
        /* Flush */
        *tty_buff_ptr = '\0';
        tty_buff_flush_unlocked();
    }
    *tty_buff_ptr = '\0';
}

/* Print characters to tty */
void tty_print_ch(const char ch)
{
    spin_lock(&tty_lock);
    tty_buff_add(ch);
    spin_unlock(&tty_lock);
}

/* Print string to tty */
void tty_print_str(const char *str)
{
    const char *str_clone = str;
    spin_lock(&tty_lock);
    while (*str_clone != '\0') {
        tty_buff_add(*str_clone);
        str_clone++;
    }
    spin_unlock(&tty_lock);
}
