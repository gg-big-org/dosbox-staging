/*
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *
 *  Copyright (C) 2022-2022  The DOSBox Staging Team
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along
 *  with this program; if not, write to the Free Software Foundation, Inc.,
 *  51 Franklin Street, Fifth Floor, Boston, MA 02110-1301, USA.
 */

#ifndef DOSBOX_GAMEBLASTER_H
#define DOSBOX_GAMEBLASTER_H

#include "dosbox.h"

#include <array>
#include <memory>
#include <queue>
#include <string>
#include <vector>

#include "inout.h"
#include "math_utils.h"
#include "mixer.h"
#include "support.h"

#include "mame/emu.h"
#include "mame/saa1099.h"
#include "../libs/residfp/resample/TwoPassSincResampler.h"

constexpr auto saa1099_chip_clock   = 14318180 / 2;
constexpr auto saa1099_rate_divisor = 10;

class Saa1099 {
public:
	Saa1099(const char *name) : chip_name(name)
	{
		assert(chip_name);
	}
	Saa1099()                           = delete;
	Saa1099(const Saa1099 &)            = delete;
	Saa1099 &operator=(const Saa1099 &) = delete;

	void Open(const io_port_t port, const std::string &filter_choice);

	void Close();
	~Saa1099()
	{
		Close();
	}

	// Audio rendering
	bool MaybeRenderFrame(AudioFrame &frame);
	std::vector<int16_t> GetFrame();
	void AudioCallback(const uint16_t requested_frames);
	void RenderUpToNow();

	// IO callback
	void WriteData(io_port_t port, io_val_t value, io_width_t width);
	void WriteControl(io_port_t port, io_val_t value, io_width_t width);

	uint8_t ReadControl(const io_port_t, const io_width_t);

private:
	// Managed objects
	mixer_channel_t channel = nullptr;

	IO_WriteHandleObject write_handlers[2] = {};
	IO_ReadHandleObject read_handler       = {};

	std::unique_ptr<saa1099_device> device                       = {};
	std::unique_ptr<reSIDfp::TwoPassSincResampler> resamplers[2] = {};

	std::queue<AudioFrame> fifo = {};

	// Static rate-related configuration
	static constexpr auto ms_per_render = millis_in_second /
	                                      (saa1099_chip_clock /
	                                       saa1099_rate_divisor);

	// Runtime state
	std::array<int16_t, 2> buf = {}; // left and right

	int16_t *p_buf[2] = {&buf[0], &buf[1]};

	double last_rendered_ms = 0;
	uint8_t control_cmd     = 0;
	const char *chip_name   = nullptr;
	bool is_open            = false;
};

class GameBlaster {
public:
	void Open(const int port_choice, const std::string &card_choice,
	          const std::string &filter_choice);

	void Close();
	~GameBlaster()
	{
		Close();
	}

private:
	// IO callbacks to the GameBlaster detection chip
	void WriteToDetectionPort(io_port_t port, io_val_t value, io_width_t width);
	uint8_t ReadFromDetectionPort(io_port_t port, io_width_t width) const;

	const char *CardName() const;

	// Managed objects
	Saa1099 saa1099[2] = {"SAA1099_0", "SAA1099_1"};

	IO_WriteHandleObject write_handler_for_detection = {};
	IO_ReadHandleObject read_handler_for_detection   = {};

	// Runtime states
	io_port_t base_port            = 0;
	bool is_standalone_gameblaster = false;
	bool is_open                   = false;
	uint8_t cms_detect_register    = 0xff;
};

#endif
