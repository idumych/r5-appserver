/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * r5host_input: an input_server device add-on for BeOS R5's input_server on
 * Renku. It reads the mouse and keyboard events that r5host (the Renku
 * window) writes to a port and hands them to the input_server as R5 input
 * messages: a pointing device with absolute coordinates, and a keyboard.
 *
 * It runs inside R5's input_server with R5's libbe, so it only uses BeOS R5
 * API. The class keeps no data members: Renku's BInputServerDevice header
 * may not match R5's class layout, so all state lives in statics.
 */

#include <InputServerDevice.h>
#include <InterfaceDefs.h>
#include <Message.h>
#include <OS.h>

#include <string.h>

#include "../accelerant/r5host_shared.h"


static input_device_ref sMouseRef = { "r5host pointer", B_POINTING_DEVICE, NULL };
static input_device_ref sKeyboardRef = { "r5host keyboard", B_KEYBOARD_DEVICE, NULL };
static thread_id sThread = -1;
static volatile bool sRunning;
static int32 sStarted;


class R5HostInput : public BInputServerDevice {
public:
								R5HostInput();
	virtual						~R5HostInput();

	virtual status_t			InitCheck();
	virtual status_t			Start(const char* device, void* cookie);
	virtual status_t			Stop(const char* device, void* cookie);
	virtual status_t			Control(const char* device, void* cookie,
									uint32 code, BMessage* message);

			void				Run();

private:
			uint8				fPadding[256];
				// room in case R5's base class is larger than Renku's
};


static R5HostInput* sDevice;


R5HostInput::R5HostInput()
{
	sDevice = this;
}


R5HostInput::~R5HostInput()
{
	sDevice = NULL;
}


status_t
R5HostInput::InitCheck()
{
	input_device_ref* devices[3] = { &sMouseRef, &sKeyboardRef, NULL };
	RegisterDevices(devices);
	return B_OK;
}


static int32
reader_thread(void*)
{
	sDevice->Run();
	return 0;
}


status_t
R5HostInput::Start(const char* device, void* cookie)
{
	if (atomic_add(&sStarted, 1) == 0) {
		sRunning = true;
		sThread = spawn_thread(reader_thread, "r5host input", B_FIRST_REAL_TIME_PRIORITY + 4, NULL);
		resume_thread(sThread);
	}
	return B_OK;
}


status_t
R5HostInput::Stop(const char* device, void* cookie)
{
	if (atomic_add(&sStarted, -1) == 1) {
		sRunning = false;
		status_t result;
		wait_for_thread(sThread, &result);
	}
	return B_OK;
}


status_t
R5HostInput::Control(const char* device, void* cookie, uint32 code,
	BMessage* message)
{
	return B_OK;
}


void
R5HostInput::Run()
{
	port_id port = -1;
	uint32 lastButtons = 0;

	while (sRunning) {
		if (port < 0) {
			port = find_port(R5HOST_INPUT_PORT);
			if (port < 0) {
				snooze(500000);
				continue;
			}
		}

		r5host_event event;
		int32 code;
		ssize_t size = read_port_etc(port, &code, &event, sizeof(event),
			B_RELATIVE_TIMEOUT, 200000);
		if (size == B_TIMED_OUT || size == B_INTERRUPTED)
			continue;
		if (size < 0) {
			port = -1;	// r5host went away
			continue;
		}
		if (code != R5HOST_EVENT_CODE || size != sizeof(event))
			continue;

		BMessage* message = new BMessage(event.what);
		message->AddInt64("when", event.when);

		switch (event.what) {
			case B_MOUSE_DOWN:
			case B_MOUSE_UP:
			case B_MOUSE_MOVED:
				// Absolute coordinates, as a tablet sends them.
				message->AddFloat("x", event.x);
				message->AddFloat("y", event.y);
				message->AddInt32("buttons", event.buttons);
				message->AddInt32("modifiers", event.modifiers);
				if (event.what == B_MOUSE_DOWN)
					message->AddInt32("clicks", event.clicks > 0 ? event.clicks : 1);
				lastButtons = event.buttons;
				break;

			case B_MOUSE_WHEEL_CHANGED:
				message->AddFloat("be:wheel_delta_x", event.wheel_x);
				message->AddFloat("be:wheel_delta_y", event.wheel_y);
				break;

			case B_KEY_DOWN:
			case B_KEY_UP:
			case B_UNMAPPED_KEY_DOWN:
			case B_UNMAPPED_KEY_UP:
			case B_MODIFIERS_CHANGED:
				message->AddInt32("modifiers", event.modifiers);
				message->AddInt32("key", event.key);
				message->AddData("states", B_UINT8_TYPE, event.states,
					sizeof(event.states));
				if (event.what == B_KEY_DOWN || event.what == B_KEY_UP) {
					message->AddInt32("raw_char", event.raw_char);
					message->AddString("bytes", event.bytes);
					for (int i = 0; event.bytes[i] != '\0'; i++)
						message->AddInt8("byte", event.bytes[i]);
					if (event.repeat > 0)
						message->AddInt32("be:key_repeat", event.repeat);
				}
				if (event.what == B_MODIFIERS_CHANGED)
					message->AddInt32("be:old_modifiers", event.old_modifiers);
				break;
		}

		if (EnqueueMessage(message) != B_OK)
			delete message;
	}

	if (port >= 0)
		port = -1;
	(void)lastButtons;
}


extern "C" BInputServerDevice*
instantiate_input_device()
{
	return new R5HostInput();
}
