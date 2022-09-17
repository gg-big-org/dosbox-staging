/*
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *
 *  Copyright (C) 2019-2022  The DOSBox Staging Team
 *  Copyright (C) 2002-2017  The DOSBox Team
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

#include "gameblaster.h"

#include "setup.h"
#include "pic.h"

#include <bitset>

void Saa1099::Open(const io_port_t port, const std::string &filter_choice)
{
	Close();
	assert(!is_open);

	// Create the SAA1099 device
	device = std::make_unique<saa1099_device>(machine_config(),
	                                          "",
	                                          nullptr,
	                                          saa1099_chip_clock,
	                                          saa1099_rate_divisor);
	device->device_start();

	// Creative included CMS chips on several Sound Blaster cards, which
	// games could use (in addition to the SB features), so we always setup
	// those handlers - even if the card type isn't a GameBlaster.
	using namespace std::placeholders;
	const auto write_data = std::bind(&Saa1099::WriteData, this, _1, _2, _3);
	const auto write_control = std::bind(&Saa1099::WriteControl, this, _1, _2, _3);

	write_handlers[0].Install(port, write_data, io_width_t::byte);
	write_handlers[1].Install(port + 1, write_control, io_width_t::byte);

	const auto read_control = std::bind(&Saa1099::ReadControl, this, _1, _2);
	read_handler.Install(port + 1, read_control, io_width_t::byte);

	// Setup the mixer and level controls
	const auto audio_callback = std::bind(&Saa1099::AudioCallback, this, _1);

	assert(chip_name);
	channel = MIXER_AddChannel(audio_callback,
	                           use_mixer_rate,
	                           chip_name,
	                           {ChannelFeature::Sleep,
	                            ChannelFeature::Stereo,
	                            ChannelFeature::ReverbSend,
	                            ChannelFeature::ChorusSend,
	                            ChannelFeature::Synthesizer});

	// The filter parameters have been tweaked by analysing real hardware
	// recordings. The results are virtually indistinguishable from the
	// real thing by ear only.
	if (filter_choice == "on") {
		constexpr auto order       = 1;
		constexpr auto cutoff_freq = 6000;
		channel->ConfigureLowPassFilter(order, cutoff_freq);
		channel->SetLowPassFilter(FilterState::On);

	} else if (!channel->TryParseAndSetCustomFilter(filter_choice)) {
		if (filter_choice != "off")
			LOG_WARNING("%s: Invalid 'cms_filter' value: '%s', using 'off'",
			            chip_name,
			            filter_choice.c_str());

		channel->SetLowPassFilter(FilterState::Off);
	}

	// Calculate rates and ratio based on the mixer's rate
	const auto frame_rate_hz = channel->GetSampleRate();

	// Setup the resampler to convert from the render rate to the mixer's frame rate
	const auto max_freq = std::max(frame_rate_hz * 0.9 / 2, 8000.0);
	for (auto &r : resamplers)
		r.reset(reSIDfp::TwoPassSincResampler::create(saa1099_chip_clock / saa1099_rate_divisor,
		                                              frame_rate_hz,
		                                              max_freq));

	assert(channel);
	assert(device);
	assert(resamplers[0]);
	assert(resamplers[1]);
}

bool Saa1099::MaybeRenderFrame(AudioFrame &frame)
{
	// Static containers setup once and reused
	static device_sound_interface::sound_stream stream;

	// Update the stream and increment our time datum
	device->sound_stream_update(stream, 0, p_buf, 1);
	last_rendered_ms += ms_per_render;

	// Resample the limited frame
	const auto l_ready = resamplers[0]->input(buf[0]);
	const auto r_ready = resamplers[1]->input(buf[1]);
	assert(l_ready == r_ready);
	const auto frame_is_ready = l_ready && r_ready;

	// Get the frame from the resampler
	if (frame_is_ready) {
		frame.left  = static_cast<float>(resamplers[0]->output());
		frame.right = static_cast<float>(resamplers[1]->output());
	}
	return frame_is_ready;
}

void Saa1099::RenderUpToNow()
{
	const auto now = PIC_FullIndex();

	// Wake up the channel and update the last rendered time datum.
	assert(channel);
	if (channel->WakeUp()) {
		last_rendered_ms = now;
		return;
	}
	// Keep rendering until we're current
	while (last_rendered_ms < now) {
		last_rendered_ms += ms_per_render;
		if (AudioFrame f = {}; MaybeRenderFrame(f))
			fifo.emplace(f);
	}
}

void Saa1099::WriteData(io_port_t, io_val_t value, io_width_t)
{
	RenderUpToNow();
	LOG_MSG("%s write data = %u", chip_name, value);
	device->data_w(0, 0, check_cast<uint8_t>(value));
}

void Saa1099::WriteControl(io_port_t, io_val_t value, io_width_t)
{
	RenderUpToNow();
	const auto control_bits = std::bitset<8>(static_cast<uint8_t>(value));
	LOG_MSG("%s write ctrl = %s", chip_name, control_bits.to_string().c_str());
	device->control_w(0, 0, check_cast<uint8_t>(value));

	constexpr uint8_t cmd_range = 0b00011111;
	control_cmd                 = value & cmd_range;
}

uint8_t Saa1099::ReadControl(const io_port_t, const io_width_t)
{
	LOG_MSG("%s read control = %u", chip_name, control_cmd);
	return control_cmd;
}

void Saa1099::AudioCallback(const uint16_t requested_frames)
{
	assert(channel);

	//if (fifo.size())
	//	LOG_MSG("%s: Queued %2lu cycle-accurate frames", CardName(), fifo.size());

	auto frames_remaining = requested_frames;

	// First, add any frames we've queued since the last callback
	while (frames_remaining && fifo.size()) {
		channel->AddSamples_sfloat(1, &fifo.front()[0]);
		fifo.pop();
		--frames_remaining;
	}
	// If the queue's run dry, render the remainder and sync-up our time datum
	while (frames_remaining) {
		if (AudioFrame f = {}; MaybeRenderFrame(f)) {
			channel->AddSamples_sfloat(1, &f[0]);
		}
		--frames_remaining;
	}
	last_rendered_ms = PIC_FullIndex();
}

void Saa1099::Close()
{
	if (!is_open)
		return;

	// Drop access to the IO ports
	for (auto &w : write_handlers)
		w.Uninstall();
	read_handler.Uninstall();

	// Stop playback
	if (channel)
		channel->Enable(false);

	// Deregister the mixer channel and remove it
	assert(channel);
	MIXER_DeregisterChannel(channel);
	channel.reset();

	// Remove the mixer channel, SAA-1099 device, and resamplers
	device.reset();
	resamplers[0].reset();
	resamplers[1].reset();

	is_open = false;
}

void GameBlaster::Open(const int port_choice, const std::string &card_choice,
                       const std::string &filter_choice)
{
	Close();
	assert(!is_open);

	is_standalone_gameblaster = (card_choice == "gb");

	// Ports are filtered and corrected by the conf system, so we simply
	// assert here
	const std::vector<io_port_t> valid_gb_ports = {
	        0x210, 0x220, 0x230, 0x240, 0x250, 0x260};
	const std::vector<io_port_t> valid_cms_ports = {
	        0x220, 0x240, 0x260, 0x280, 0x2a0, 0x2c0, 0x2e0, 0x300};
	const auto valid_ports = is_standalone_gameblaster ? valid_gb_ports
	                                                   : valid_cms_ports;
	base_port              = check_cast<io_port_t>(port_choice);
	assert(contains(valid_ports, base_port));

	saa1099[0].Open(base_port, filter_choice);
	saa1099[1].Open(base_port + 2, filter_choice);

	// Standalone GameBlaster cards came with a dedicated chip on
	// it that could be used for detection. So we setup those handlers for
	// this chip only if the card-type is a GameBlaster:
	using namespace std::placeholders;
	if (is_standalone_gameblaster) {
		const auto read_from_detection_port = std::bind(
		        &GameBlaster::ReadFromDetectionPort, this, _1, _2);
		const auto write_to_detection_port = std::bind(
		        &GameBlaster::WriteToDetectionPort, this, _1, _2, _3);

		read_handler_for_detection.Install(base_port + 4,
		                                   read_from_detection_port,
		                                   io_width_t::byte,
		                                   16);
		write_handler_for_detection.Install(base_port + 4,
		                                    write_to_detection_port,
		                                    io_width_t::byte,
		                                    12);
	}

	LOG_MSG("%s: Running on port %xh with two %0.3f MHz Phillips SAA-1099 chips",
	        CardName(),
	        base_port,
	        saa1099_chip_clock / 1e6);

	is_open = true;
}

void GameBlaster::WriteToDetectionPort(io_port_t port, io_val_t value, io_width_t)
{
	switch (port - base_port) {
	case 0x6:
	case 0x7: cms_detect_register = check_cast<uint8_t>(value); break;
	}
}

uint8_t GameBlaster::ReadFromDetectionPort(io_port_t port, io_width_t) const
{
	uint8_t retval = 0xff;
	switch (port - base_port) {
	case 0x4:
		retval = 0x7f;
		break;
	case 0xa:
	case 0xb:
		retval = cms_detect_register;
		break;
	}
	return retval;
}

const char *GameBlaster::CardName() const
{
	return is_standalone_gameblaster ? "GAMEBLASTER" : "CMS";
}

void GameBlaster::Close()
{
	if (!is_open)
		return;

	LOG_INFO("%s: Shutting down", CardName());

	write_handler_for_detection.Uninstall();
	read_handler_for_detection.Uninstall();

	// Stop the devices
	saa1099[0].Close();
	saa1099[1].Close();

	is_open = false;
}

GameBlaster gameblaster;

void CMS_ShutDown([[maybe_unused]] Section* configuration)
{
	gameblaster.Close();
}

void CMS_Init(Section* configuration)
{
	Section_prop *section = static_cast<Section_prop *>(configuration);
	gameblaster.Open(section->Get_hex("sbbase"),
	                 section->Get_string("sbtype"),
	                 section->Get_string("cms_filter"));

	section->AddDestroyFunction(&CMS_ShutDown, true);
}
