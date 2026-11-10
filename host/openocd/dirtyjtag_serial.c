// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * DirtyJTAG over a serial port (e.g. FemtoRV32 softcore on iCESugar-nano,
 * reached through the iCELink USB CDC UART).
 *
 * Derived from the DirtyJTAG USB driver (phdussud/openocd-devkits).
 * Transport framing, both directions: LEN (0..64) followed by LEN bytes.
 * The device answers every frame (LEN may be 0).
 */
/***************************************************************************
 *   Copyright (C) 2020 Jean THOMAS                                        *
 *   pub0@git.jeanthomas.me                                                *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 *   This program is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program.  If not, see <http://www.gnu.org/licenses/>. *
 ***************************************************************************/

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif


/* project specific includes */
#include <jtag/interface.h>
#include <jtag/commands.h>
#include <helper/time_support.h>
#include <helper/bits.h>
#include <helper/replacements.h>
#include <helper/command.h>
#include <termios.h>
#include <fcntl.h>
#include <unistd.h>
#include <poll.h>
#include <errno.h>
#include <sys/ioctl.h>
#ifdef __APPLE__
#include <IOKit/serial/ioss.h>
#endif


/**
 * Serial settings
 */
#define DIRTYJTAG_SERIAL_TIMEOUT_MS 2000
static char *dirtyjtag_serial_port;
static unsigned int dirtyjtag_serial_baud = 115200;
static int serial_fd = -1;

enum dirtyJtagCmd
{
    CMD_STOP = 0x00,
    CMD_INFO = 0x01,
    CMD_FREQ = 0x02,
    CMD_XFER = 0x03,
    CMD_SETSIG = 0x04,
    CMD_GETSIG = 0x05,
    CMD_CLK = 0x06
};

/* Modifiers applicable only to DirtyJTAG2 */
enum CommandModifier
{
    EXTEND_LENGTH = 0x40,
    NO_READ = 0x80,
	READOUT = 0x80
};

struct version_specific
{
    uint8_t no_read;   // command modifer for xfer no read
    uint16_t max_bits; // max bit count that can be transferred
};

static struct version_specific dirtyjtag_v_options[3] = {{0, 240}, {0, 240}, {NO_READ, 496}};
static int dirtyjtag_version;
enum dirtyJtagSig
{
    SIG_TCK = (1 << 1),
    SIG_TDI = (1 << 2),
    SIG_TDO = (1 << 3),
    SIG_TMS = (1 << 4),
    SIG_TRST = (1 << 5),
    SIG_SRST = (1 << 6)
};

/*
 * Serial transport
 */
static int serial_read_exact(uint8_t *buf, size_t len)
{
	size_t got = 0;
	while (got < len) {
		struct pollfd pfd = { .fd = serial_fd, .events = POLLIN };
		int r = poll(&pfd, 1, DIRTYJTAG_SERIAL_TIMEOUT_MS);
		if (r == 0) {
			LOG_ERROR("dirtyjtag_serial: timeout (%zu/%zu bytes)", got, len);
			return ERROR_JTAG_DEVICE_ERROR;
		}
		if (r < 0) {
			if (errno == EINTR)
				continue;
			LOG_ERROR("dirtyjtag_serial: poll: %s", strerror(errno));
			return ERROR_JTAG_DEVICE_ERROR;
		}
		ssize_t n = read(serial_fd, buf + got, len - got);
		if (n < 0) {
			if (errno == EAGAIN || errno == EINTR)
				continue;
			LOG_ERROR("dirtyjtag_serial: read: %s", strerror(errno));
			return ERROR_JTAG_DEVICE_ERROR;
		}
		got += n;
	}
	return ERROR_OK;
}

static int serial_write_all(const uint8_t *buf, size_t len)
{
	size_t done = 0;
	while (done < len) {
		ssize_t n = write(serial_fd, buf + done, len - done);
		if (n < 0) {
			if (errno == EAGAIN || errno == EINTR) {
				struct pollfd pfd = { .fd = serial_fd, .events = POLLOUT };
				poll(&pfd, 1, DIRTYJTAG_SERIAL_TIMEOUT_MS);
				continue;
			}
			LOG_ERROR("dirtyjtag_serial: write: %s", strerror(errno));
			return ERROR_JTAG_DEVICE_ERROR;
		}
		done += n;
	}
	return ERROR_OK;
}

/* send one command frame (<= 64 bytes) */
static int dirtyjtag_frame_write(const uint8_t *buf, size_t len)
{
	uint8_t frame[1 + 64];
	assert(len <= 64);
	frame[0] = len;
	if (len)
		memcpy(&frame[1], buf, len);
	return serial_write_all(frame, len + 1);
}

/* receive one response frame, *read = payload length */
static int dirtyjtag_frame_read(uint8_t *buf, int *read)
{
	uint8_t len;
	int res = serial_read_exact(&len, 1);
	if (res != ERROR_OK)
		return res;
	if (len > 64) {
		LOG_ERROR("dirtyjtag_serial: bad response length %u", len);
		return ERROR_JTAG_DEVICE_ERROR;
	}
	*read = len;
	return len ? serial_read_exact(buf, len) : ERROR_OK;
}

static speed_t dirtyjtag_baud_const(unsigned int baud)
{
	switch (baud) {
	case 9600: return B9600;
	case 19200: return B19200;
	case 38400: return B38400;
	case 57600: return B57600;
	case 115200: return B115200;
	case 230400: return B230400;
#ifdef B460800
	case 460800: return B460800;
#endif
#ifdef B921600
	case 921600: return B921600;
#endif
#ifdef B1000000
	case 1000000: return B1000000;
#endif
#ifdef B2000000
	case 2000000: return B2000000;
#endif
#ifdef B3000000
	case 3000000: return B3000000;
#endif
	default: return 0;
	}
}

static int dirtyjtag_serial_open(void)
{
	struct termios t;

	if (!dirtyjtag_serial_port) {
		LOG_ERROR("dirtyjtag_serial: no port configured (use 'dirtyjtag_serial port <tty>')");
		return ERROR_JTAG_INIT_FAILED;
	}
	serial_fd = open(dirtyjtag_serial_port, O_RDWR | O_NOCTTY | O_NONBLOCK);
	if (serial_fd < 0) {
		LOG_ERROR("dirtyjtag_serial: cannot open %s: %s", dirtyjtag_serial_port, strerror(errno));
		return ERROR_JTAG_INIT_FAILED;
	}
	if (tcgetattr(serial_fd, &t) != 0) {
		LOG_ERROR("dirtyjtag_serial: tcgetattr: %s", strerror(errno));
		goto fail;
	}
	cfmakeraw(&t);
	t.c_cflag |= CLOCAL | CREAD;
	t.c_cflag &= ~(CSTOPB | PARENB | CRTSCTS);
	t.c_cc[VMIN] = 0;
	t.c_cc[VTIME] = 0;

	speed_t sp = dirtyjtag_baud_const(dirtyjtag_serial_baud);
#ifdef __APPLE__
	if (!sp)
		sp = B115200; /* real rate set via IOSSIOSPEED below */
#else
	if (!sp) {
		LOG_ERROR("dirtyjtag_serial: unsupported baud rate %u", dirtyjtag_serial_baud);
		goto fail;
	}
#endif
	cfsetispeed(&t, sp);
	cfsetospeed(&t, sp);
	if (tcsetattr(serial_fd, TCSANOW, &t) != 0) {
		LOG_ERROR("dirtyjtag_serial: tcsetattr: %s", strerror(errno));
		goto fail;
	}
#ifdef __APPLE__
	if (!dirtyjtag_baud_const(dirtyjtag_serial_baud)) {
		speed_t s = dirtyjtag_serial_baud;
		if (ioctl(serial_fd, IOSSIOSPEED, &s) != 0) {
			LOG_ERROR("dirtyjtag_serial: IOSSIOSPEED %u: %s", dirtyjtag_serial_baud, strerror(errno));
			goto fail;
		}
	}
#endif
	/* resynchronise framing: >=65 zero bytes are all treated as pings */
	uint8_t zeros[80] = {0};
	if (serial_write_all(zeros, sizeof(zeros)) != ERROR_OK)
		goto fail;
	usleep(100000 + 80 * 10 * 1000000ULL / dirtyjtag_serial_baud);
	tcflush(serial_fd, TCIFLUSH);

	/* ping */
	int read;
	uint8_t buf[64];
	if (dirtyjtag_frame_write(NULL, 0) != ERROR_OK ||
	    dirtyjtag_frame_read(buf, &read) != ERROR_OK || read != 0) {
		LOG_ERROR("dirtyjtag_serial: no answer from device on %s @ %u baud",
			  dirtyjtag_serial_port, dirtyjtag_serial_baud);
		goto fail;
	}
	return ERROR_OK;
fail:
	close(serial_fd);
	serial_fd = -1;
	return ERROR_JTAG_INIT_FAILED;
}

/**
 * Utils

static int min(int a, int b)
{
	return (a < b) ? a : b;
}
*/
static unsigned char swap_bits(unsigned char x)
{
	const unsigned char lut[16] = {
		0x0, 0x8, 0x4, 0xc, 0x2, 0xa, 0x6, 0xe, 0x1, 0x9, 0x5, 0xd, 0x3, 0xb, 0x7, 0xf};

	return lut[x & 0xF] << 4 | lut[x >> 4];
}

/*
 * DirtyJTAG command buffer code
 */
#define DIRTYJTAG_BUFFER_SIZE 64
static const size_t dirtyjtag_buffer_size = DIRTYJTAG_BUFFER_SIZE;
static uint8_t dirtyjtag_buffer[DIRTYJTAG_BUFFER_SIZE];
static size_t dirtyjtag_buffer_use;

struct dirtyjtag_scan_info
{
	int bits_to_read;
	uint8_t *read_buffer;
	uint8_t *read_buffer_start;
	int bit_index;
	bool last_bit;
	struct scan_command *scan_cmd;
	struct dirtyjtag_scan_info *next;
};

static struct dirtyjtag_scan_info *dirtyjtag_scan_queue;
static struct dirtyjtag_scan_info *dirtyjtag_scan_tail;
static struct dirtyjtag_scan_info *dirtyjtag_scan_free_list;
/* allocate from the free list or heap alloc*/
static struct dirtyjtag_scan_info *allocate_scan_info(void)
{
	struct dirtyjtag_scan_info *scan_info;
	if (dirtyjtag_scan_free_list)
	{
		scan_info = dirtyjtag_scan_free_list;
		dirtyjtag_scan_free_list = dirtyjtag_scan_free_list->next;
	}
	else
	{
		scan_info = (struct dirtyjtag_scan_info *)malloc(sizeof(struct dirtyjtag_scan_info));
		if (scan_info == NULL)
		{
			LOG_ERROR("dirtyjtag: unable to allocate scan info");
			return NULL;
		}
	}		
	scan_info->next = NULL;
	if (dirtyjtag_scan_queue == NULL)
		dirtyjtag_scan_queue = scan_info;
	else
		dirtyjtag_scan_tail->next = scan_info;
	dirtyjtag_scan_tail = scan_info;
	return scan_info;
}

/* delete the head of the queue*/
static void release_scan_info_head(struct dirtyjtag_scan_info *scan_info)
{
	assert(dirtyjtag_scan_queue == scan_info);
	dirtyjtag_scan_queue = scan_info->next;
	if (dirtyjtag_scan_tail == scan_info)
		dirtyjtag_scan_tail = NULL;
	scan_info->next = dirtyjtag_scan_free_list;
	dirtyjtag_scan_free_list = scan_info;
}


static int dirtyjtag_buffer_flush(void)
{
	size_t sent = 0;
	int res = ERROR_OK;

	if (dirtyjtag_buffer_use == 0)
	{
		return res;
	}
	size_t to_send = dirtyjtag_buffer_use;
	if (dirtyjtag_buffer_use < dirtyjtag_buffer_size)
	{
    	dirtyjtag_buffer[dirtyjtag_buffer_use] = CMD_STOP;
		to_send += 1;
	}

	(void)sent;
	dirtyjtag_buffer_use = 0;
	res = dirtyjtag_frame_write(dirtyjtag_buffer, to_send);
	if (res != ERROR_OK)
		return res;

	/* the device answers every frame */
	uint8_t tdo_buf[64];
	int tdo_buf_index = 0;
	int read = 0;
	res = dirtyjtag_frame_read(tdo_buf, &read);
	if (res != ERROR_OK)
		return res;

	/* process all pending scan read */
	struct dirtyjtag_scan_info *scan_info = dirtyjtag_scan_queue;
	while (scan_info)
	{
		assert(scan_info == dirtyjtag_scan_queue);
		struct dirtyjtag_scan_info *next = scan_info->next;
		if (scan_info->last_bit || (scan_info->bits_to_read > 0))
		{
			assert(scan_info->bits_to_read == 0 || scan_info->bit_index % 8 == 0); // we segment reads on byte boundary
			int bytes_to_read = (scan_info->bits_to_read + 7) / 8;
			assert((tdo_buf_index + bytes_to_read + !!scan_info->last_bit) <= read);
			for (int i = 0; i < bytes_to_read; i++)
			{
				scan_info->read_buffer[i] = swap_bits(tdo_buf[tdo_buf_index++]);
			}
			int last_byte_for_last_bit = -1;
			scan_info->read_buffer += bytes_to_read;
			scan_info->bit_index += scan_info->bits_to_read;
			if (scan_info->last_bit && ((scan_info->bit_index % 8) == 0))
			{
				//we need another byte for last bit
				assert(read == bytes_to_read + 1);
				assert(bytes_to_read < 64);
				scan_info->read_buffer[0] = 0; //init last byte
				last_byte_for_last_bit = 0;
			}

			scan_info->bits_to_read = 0;
			if (scan_info->last_bit)
			{
				uint8_t last_bit_byte = tdo_buf[tdo_buf_index++];
				scan_info->read_buffer[last_byte_for_last_bit] = (scan_info->read_buffer[last_byte_for_last_bit] &
																  ~(1 << (scan_info->bit_index % 8))) | (!!last_bit_byte << (scan_info->bit_index % 8));
				res = jtag_read_buffer(scan_info->read_buffer_start, scan_info->scan_cmd);
				if (res != ERROR_OK)
					res = ERROR_JTAG_QUEUE_FAILED;
				free(scan_info->read_buffer_start);
				scan_info->read_buffer = NULL;
				scan_info->read_buffer_start = NULL;
				scan_info->last_bit = false;
				scan_info->bit_index = 0;
				scan_info->scan_cmd = NULL;
				if (next == NULL)
				{
					release_scan_info_head(scan_info);
				}
			}
		}
		if (next)
			release_scan_info_head(scan_info);
		scan_info = next;
	}
	if (read != tdo_buf_index) {
		LOG_ERROR("dirtyjtag_serial: response length mismatch (%d != %d)", read, tdo_buf_index);
		return ERROR_JTAG_DEVICE_ERROR;
	}
	return res;
}

static struct dirtyjtag_scan_info* prepare_for_scan_input(uint8_t *_read_buffer, struct scan_command *cmd)
{
	struct dirtyjtag_scan_info *scan_info = allocate_scan_info();
	if (scan_info == NULL)
		return NULL;
	scan_info->bits_to_read = 0;
	scan_info->read_buffer_start = _read_buffer;
	scan_info->read_buffer = scan_info->read_buffer_start;
	scan_info->bit_index = 0;
	scan_info->last_bit = false;
	scan_info->scan_cmd = cmd;
	return scan_info;
}

static uint8_t* dirtyjtag_get_buffer_ptr_for_length(size_t length)
{
	assert(length <= dirtyjtag_buffer_size);
	if ((dirtyjtag_buffer_use + length) > dirtyjtag_buffer_size)
	{
		dirtyjtag_buffer_flush();
	}
	uint8_t* ptr = &dirtyjtag_buffer[dirtyjtag_buffer_use];
	dirtyjtag_buffer_use += length;
	return ptr;
}


static void dirtyjtag_buffer_append(const uint8_t *command, size_t length)
{
	assert(command != NULL);
	uint8_t* ptr = dirtyjtag_get_buffer_ptr_for_length(length);
	memcpy(ptr, command, length);
}

/**
 * Add one TCK/TMS/TDI sample to send buffer.
 */
static void dirtyjtag_write(int tck, int tms, int tdi)
{
	uint8_t command[] = {
		CMD_SETSIG,
		SIG_TCK | SIG_TMS | SIG_TDI,
		(tck ? SIG_TCK : 0) | (tms ? SIG_TMS : 0) | (tdi ? SIG_TDI : 0)};
	dirtyjtag_buffer_append(command, sizeof(command) / sizeof(command[0]));
}

/**
 * Read TDO pin
 */
static void dirtyjtag_get_last_bit(struct dirtyjtag_scan_info *scan_info)
{
	uint8_t command[] = {
		CMD_GETSIG};
	dirtyjtag_buffer_append(command, sizeof(command) / sizeof(command[0]));
	scan_info->last_bit = true;
}

/**
 * Send bunch of clock pulses
 */
static void dirtyjtag_clk(int num_cycles, int tms, int tdi)
{
	uint8_t command[] = {
		CMD_CLK,
		(tms ? SIG_TMS : 0) | (tdi ? SIG_TDI : 0),
		0};

	/*
	 * We can only do 255 clock pulses in one command, so we need
	 * to send multiple clock commands.
	 */
	while (num_cycles > 0)
	{
		command[2] = MIN(255, num_cycles);
		num_cycles -= MIN(255, num_cycles);
		dirtyjtag_buffer_append(command, sizeof(command) / sizeof(command[0]));
	}
}

/**
 * Control /TRST and /SYSRST pins.
 * Perform immediate bitbang transaction.
 */
static int dirtyjtag_reset(int trst, int srst)
{
	uint8_t command[] = {
		CMD_SETSIG,
		SIG_TRST | SIG_SRST,
		(trst ? 0 : SIG_TRST) | (srst ? 0 :SIG_SRST)};

	LOG_DEBUG("dirtyjtag_reset(%d,%d)", trst, srst);
	dirtyjtag_buffer_append(command, sizeof(command) / sizeof(command[0]));
	dirtyjtag_buffer_flush();
	return ERROR_OK;
}

static int dirtyjtag_speed(int divisor)
{
	uint8_t command[] = {
		CMD_FREQ,
		divisor >> 8,
		divisor};

	dirtyjtag_buffer_append(command, sizeof(command) / sizeof(command[0]));
	dirtyjtag_buffer_flush();
	return ERROR_OK;
}
static int dirtyjtag_getversion(void)
{
	int actual_length;
	int res;
	uint8_t buf[] = {CMD_INFO,
					 CMD_STOP};
	uint8_t rx_buf[64];
	res = dirtyjtag_frame_write(buf, 2);
	if (res == ERROR_OK)
		res = dirtyjtag_frame_read(rx_buf, &actual_length);
	if (res != ERROR_OK) {
		LOG_ERROR("dirtyjtag_getversion: serial transfer failed");
		return ERROR_JTAG_INIT_FAILED;
	}
	if (actual_length < 6 || strncmp("DJTAG", (char *)rx_buf, 5))
	{
		LOG_INFO("dirtyJtag version unknown");
		dirtyjtag_version = 0;
		return ERROR_JTAG_INIT_FAILED;
	}
	int lversion = atoi((char *)&rx_buf[5]);
	dirtyjtag_version = (lversion >= 2) ? 2 : 1;
	LOG_INFO("dirtyjtag version %d", dirtyjtag_version);
	return ERROR_OK;
}
static int dirtyjtag_init(void)
{
	int res = dirtyjtag_serial_open();
	if (res != ERROR_OK)
		return res;
	res = dirtyjtag_getversion();
	if (res != ERROR_OK)
		return ERROR_JTAG_INIT_FAILED;
	dirtyjtag_buffer_use = 0;
	return ERROR_OK;
}

static int dirtyjtag_quit(void)
{
	if (serial_fd >= 0)
		close(serial_fd);
	serial_fd = -1;
	free(dirtyjtag_serial_port);
	dirtyjtag_serial_port = NULL;
	/* delete all scan_info in free list */
	struct dirtyjtag_scan_info *scan_info = dirtyjtag_scan_free_list;
	while (scan_info)
	{
		struct dirtyjtag_scan_info *next = scan_info->next;
		free(scan_info);
		scan_info = next;
	}

	return ERROR_OK;
}

static int dirtyjtag_speed_div(int divisor, int *khz)
{
	*khz = divisor;
	return ERROR_OK;
}

static int dirtyjtag_khz(int khz, int *divisor)
{
	if (khz == 0)
	{
		LOG_DEBUG("RCLK not supported");
		return ERROR_FAIL;
	}

	*divisor = (khz < 16000) ? khz : 16000;
	*divisor = MAX(5, *divisor);
	return ERROR_OK;
}

COMMAND_HANDLER(dirtyjtag_serial_handle_port_command)
{
	if (CMD_ARGC != 1)
		return ERROR_COMMAND_SYNTAX_ERROR;
	free(dirtyjtag_serial_port);
	dirtyjtag_serial_port = strdup(CMD_ARGV[0]);
	return ERROR_OK;
}

COMMAND_HANDLER(dirtyjtag_serial_handle_baud_command)
{
	if (CMD_ARGC != 1)
		return ERROR_COMMAND_SYNTAX_ERROR;
	COMMAND_PARSE_NUMBER(uint, CMD_ARGV[0], dirtyjtag_serial_baud);
	return ERROR_OK;
}

static const struct command_registration dirtyjtag_serial_subcommand_handlers[] = {
	{
		.name = "port",
		.handler = dirtyjtag_serial_handle_port_command,
		.mode = COMMAND_CONFIG,
		.help = "serial device of the DirtyJTAG probe",
		.usage = "/dev/tty...",
	},
	{
		.name = "baud",
		.handler = dirtyjtag_serial_handle_baud_command,
		.mode = COMMAND_CONFIG,
		.help = "serial baud rate (must match the gateware, default 115200)",
		.usage = "rate",
	},
	COMMAND_REGISTRATION_DONE
};

static const struct command_registration dirtyjtag_command_handlers[] = {
	{
		.name = "dirtyjtag_serial",
		.mode = COMMAND_ANY,
		.help = "DirtyJTAG serial adapter commands",
		.usage = "",
		.chain = dirtyjtag_serial_subcommand_handlers,
	},
	COMMAND_REGISTRATION_DONE
};

static void syncbb_state_move(enum tap_state state, int skip)
{
	int i = 0, tms = 0, prev_tms = -1;
	int clk_count = 0;

	// don't do anything if we are already in the right state; but do execute always the TAP_RESET
	if (tap_get_state() == state && state != TAP_RESET)
		return;

	uint8_t tms_scan = tap_get_tms_path(tap_get_state(), state);
	int tms_count = tap_get_tms_path_len(tap_get_state(), state);
	for (i = skip; i < tms_count; i++)
	{
		tms = (tms_scan >> i) & 1;
		if (tms != prev_tms && clk_count > 0)
		{
			dirtyjtag_clk(clk_count, prev_tms, 0);
			clk_count = 0;
		}
		clk_count++;
		prev_tms = tms;
	}
	if (clk_count > 0)
	{
		dirtyjtag_clk(clk_count, prev_tms, 0);
	}

	tap_set_state(state);
}

/**
 * Clock a bunch of TMS transitions, to change the JTAG
 * state machine.
 */
static int syncbb_execute_tms(struct jtag_command *cmd)
{
	unsigned num_bits = cmd->cmd.tms->num_bits;
	const uint8_t *bits = cmd->cmd.tms->bits;

	LOG_DEBUG_IO("TMS: %d bits", num_bits);

	int tms = 0, prev_tms = -1;
	int clk_count = 0;
	for (unsigned i = 0; i < num_bits; i++)
	{
		tms = ((bits[i / 8] >> (i % 8)) & 1);
		if (tms != prev_tms && clk_count > 0)
		{
			dirtyjtag_clk(clk_count, prev_tms, 0);
			clk_count = 0;
		}
		clk_count++;
		prev_tms = tms;
	}
	if (clk_count > 0)
	{
		dirtyjtag_clk(clk_count, prev_tms, 0);
	}

	return ERROR_OK;
}

static int syncbb_path_move(struct pathmove_command *cmd)
{
	unsigned int state_count;
	int tms = 0, prev_tms = -1;
	int clk_count = 0;
	for (state_count = 0; state_count < cmd->num_states; state_count++)
	{
		if (tap_state_transition(tap_get_state(), false) == cmd->path[state_count])
		{
			tms = 0;
		}
		else if (tap_state_transition(tap_get_state(), true) == cmd->path[state_count])
		{
			tms = 1;
		}
		else
		{
			LOG_ERROR("BUG: %s -> %s isn't a valid TAP transition",
					  tap_state_name(tap_get_state()),
					  tap_state_name(cmd->path[state_count]));
			return ERROR_JTAG_TRANSITION_INVALID;
		}

		if (tms != prev_tms && clk_count > 0)
		{
			dirtyjtag_clk(clk_count, prev_tms, 0);
			clk_count = 0;
		}
		clk_count++;
		prev_tms = tms;
		tap_set_state(cmd->path[state_count]);
	}

	if (clk_count > 0)
	{
		dirtyjtag_clk(clk_count, prev_tms, 0);
	}

	return ERROR_OK;
}

static void syncbb_runtest(int num_cycles, enum tap_state state)
{
	/* only do a state_move when we're not already in IDLE */
	if (tap_get_state() != TAP_IDLE)
	{
		syncbb_state_move(TAP_IDLE, 0);
	}

	dirtyjtag_clk(num_cycles, 0, 0);

    /* finish in end_state */
	syncbb_state_move(state, 0);
}

/**
 * CMD_XFER:
 *   Read TDO
 *   Set TDI
 *   Set TCK high
 *	 Set TCK low
 *
 * Bitbang:
 *   Read TDO
 *   Set TDI, TMS, TCK low
 *   Set TCK high
 *
 */
static int syncbb_scan(struct scan_command *cmd)
{
	uint8_t *buffer = NULL;
	int retval = ERROR_OK;
	int scan_size = jtag_build_buffer(cmd, &buffer);
	enum scan_type type = jtag_scan_type(cmd);
	int sent_bits, i, sent_bytes;
	size_t buffer_pos = 0;
	uint8_t xfer_header[2] = {
							 CMD_XFER,
							 0};
	int pos_last_byte = (scan_size - 1) / 8;
	int pos_last_bit = (scan_size - 1) % 8;
	bool last_bit = !!(buffer[pos_last_byte] & (1 << pos_last_bit));
	struct dirtyjtag_scan_info *scan_info = NULL;

	assert(scan_size > 0);
	scan_size--;

	if (cmd->ir_scan)
	{
		syncbb_state_move(TAP_IRSHIFT, 0);
	}
	else
	{
		syncbb_state_move(TAP_DRSHIFT, 0);
	}

	if (type == SCAN_OUT)
		xfer_header[0] |= dirtyjtag_v_options[dirtyjtag_version].no_read;
	if (!(xfer_header[0] & dirtyjtag_v_options[dirtyjtag_version].no_read))
	{
		scan_info = prepare_for_scan_input(buffer, cmd);
		if (scan_info == NULL)
		{
			free(buffer);
			return ERROR_FAIL;
		}
	}

	while (scan_size > 0)
	{
		sent_bits = MIN(dirtyjtag_v_options[dirtyjtag_version].max_bits, scan_size);
		assert(!(sent_bits & 0x7) || (sent_bits == scan_size));
		sent_bytes = (sent_bits + 7) / 8;
		if (sent_bits > 255)
		{
			xfer_header[0] |= EXTEND_LENGTH;
			xfer_header[1] = sent_bits - 256;
		}
		else
		{
			xfer_header[0] &= ~EXTEND_LENGTH;
			xfer_header[1] = sent_bits;
		}
		uint8_t *buf_ptr = dirtyjtag_get_buffer_ptr_for_length(sent_bytes + 2);

		buf_ptr[0] = xfer_header[0];
		buf_ptr[1] = xfer_header[1];
		uint8_t *lbuffer = &buffer[buffer_pos];
		if (type != SCAN_IN)
		{
			/* Set TDI bits */
			for (i = 0; i < sent_bytes; i++)
			{
				buf_ptr[i + 2] = swap_bits(lbuffer[i]);
			}
		}
		else
		{
			/* Set TDI to 0 */
			memset(&buf_ptr[2], 0, sent_bytes);
		}

		if (!dirtyjtag_v_options[dirtyjtag_version].no_read || (type != SCAN_OUT))
		{
			scan_info->bits_to_read += sent_bits;
		}

		scan_size -= sent_bits;
		buffer_pos += sent_bytes;
	}
	/* last bit */
	if (dirtyjtag_version == 1)
	{
		dirtyjtag_write(0, 1, last_bit);
		dirtyjtag_write(1, 1, last_bit);
		if (type != SCAN_OUT)
		{
			dirtyjtag_get_last_bit(scan_info);
		}
		dirtyjtag_write(0, 1, last_bit);
	}
	else
	{
		uint8_t xfer_last_bit[] = {
			CMD_CLK | ((type != SCAN_OUT) ? READOUT : 0x00),
			(last_bit ? SIG_TDI : 0x00) | SIG_TMS,
			1
		};
		dirtyjtag_buffer_append(xfer_last_bit, sizeof(xfer_last_bit) / sizeof(xfer_last_bit[0]));
		if (type != SCAN_OUT)
		{
			scan_info->last_bit = true;
		}
	}

	/* we *KNOW* the above loop transitioned out of
	* the shift state, so we skip the first state
	* and move directly to the end state.
	*/
	syncbb_state_move(cmd->end_state, 1);
	if (!scan_info)
		free(buffer);
	return retval;
}

static int syncbb_execute_queue(struct jtag_command *cmd_queue)
{
	struct jtag_command *cmd = cmd_queue; /* currently processed command */
	int retval;

	/* return ERROR_OK, unless a jtag_read_buffer returns a failed check
	 * that wasn't handled by a caller-provided error handler
	 */
	retval = ERROR_OK;

	while (retval == ERROR_OK && cmd)
	{
		switch (cmd->type)
		{
		case JTAG_RESET:
			LOG_DEBUG_IO("reset trst: %i srst %i", cmd->cmd.reset->trst, cmd->cmd.reset->srst);

			if ((cmd->cmd.reset->trst == 1) ||
				(cmd->cmd.reset->srst &&
				 (jtag_get_reset_config() & RESET_SRST_PULLS_TRST)))
			{
				tap_set_state(TAP_RESET);
			}
			dirtyjtag_reset(cmd->cmd.reset->trst, cmd->cmd.reset->srst);
			break;

		case JTAG_RUNTEST:
			LOG_DEBUG_IO("runtest %i cycles, end in %s", cmd->cmd.runtest->num_cycles,
						 tap_state_name(cmd->cmd.runtest->end_state));

			syncbb_runtest(cmd->cmd.runtest->num_cycles, cmd->cmd.runtest->end_state);
			break;

		case JTAG_STABLECLOCKS:
			dirtyjtag_clk(cmd->cmd.stableclocks->num_cycles,
						  ((tap_get_state() == TAP_RESET) ? SIG_TMS : 0), 0);
			break;

		case JTAG_TLR_RESET: /* renamed from JTAG_STATEMOVE */
			LOG_DEBUG_IO("statemove end in %s", tap_state_name(cmd->cmd.statemove->end_state));

			syncbb_state_move(cmd->cmd.statemove->end_state, 0);
			break;

		case JTAG_PATHMOVE:
			LOG_DEBUG_IO("pathmove: %i states, end in %s", cmd->cmd.pathmove->num_states,
						 tap_state_name(cmd->cmd.pathmove->path[cmd->cmd.pathmove->num_states - 1]));

			retval = syncbb_path_move(cmd->cmd.pathmove);
			break;

		case JTAG_SCAN:
			LOG_DEBUG_IO("%s scan end in %s", (cmd->cmd.scan->ir_scan) ? "IR" : "DR",
						 tap_state_name(cmd->cmd.scan->end_state));


			retval = syncbb_scan(cmd->cmd.scan);

			break;

		case JTAG_SLEEP:
			retval = dirtyjtag_buffer_flush();
			jtag_sleep(cmd->cmd.sleep->us);
			break;

        case JTAG_TMS:
			retval = syncbb_execute_tms(cmd);
			break;
		default:
			LOG_ERROR("BUG: unknown JTAG command type 0x%X", cmd->type);
			retval = ERROR_FAIL;
		}
		cmd = cmd->next;
	}
	if (retval != ERROR_OK)
		return retval;
	return dirtyjtag_buffer_flush();
}

static struct jtag_interface dirtyjtag_interface = {
	.supported = DEBUG_CAP_TMS_SEQ,
	.execute_queue = syncbb_execute_queue,
};

struct adapter_driver dirtyjtag_serial_adapter_driver = {
	.name = "dirtyjtag_serial",
	.transport_ids = TRANSPORT_JTAG,
	.transport_preferred_id = TRANSPORT_JTAG,
	.commands = dirtyjtag_command_handlers,

	.init = dirtyjtag_init,
	.quit = dirtyjtag_quit,
	.reset = dirtyjtag_reset,
	.speed = dirtyjtag_speed,
	.khz = dirtyjtag_khz,
	.speed_div = dirtyjtag_speed_div,

	.jtag_ops = &dirtyjtag_interface,
};
