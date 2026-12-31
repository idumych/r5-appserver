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

#include <Clipboard.h>
#include <InputServerDevice.h>
#include <InterfaceDefs.h>
#include <Message.h>
#include <OS.h>

#include <stdlib.h>
#include <string.h>

#include "../accelerant/r5host_shared.h"


static input_device_ref sMouseRef = { "r5host pointer", B_POINTING_DEVICE, NULL };
static input_device_ref sKeyboardRef = { "r5host keyboard", B_KEYBOARD_DEVICE, NULL };
static thread_id sThread = -1;
static thread_id sClipThread = -1;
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


/*!	Reads R5's clipboard text, or returns NULL. Free the result. */
static char*
r5_clipboard_text(ssize_t* _length)
{
	char* text = NULL;
	if (be_clipboard == NULL || !be_clipboard->Lock())
		return NULL;
	const void* data;
	ssize_t length;
	BMessage* clip = be_clipboard->Data();
	if (clip != NULL && clip->FindData("text/plain", B_MIME_TYPE, &data,
			&length) == B_OK && length > 0 && length <= R5HOST_CLIP_MAX) {
		text = (char*)malloc(length);
		if (text != NULL) {
			memcpy(text, data, length);
			*_length = length;
		}
	}
	be_clipboard->Unlock();
	return text;
}


/*!	Bridges R5's clipboard with Renku's: text copied in R5 goes to r5host,
	text r5host sends goes into R5's clipboard. R5's clipboard lives in R5's
	registrar; the input_server is an R5 BApplication, so be_clipboard works
	here. It is polled: no message loop of our own.
*/
static int32
clipboard_thread(void*)
{
	char* buffer = (char*)malloc(R5HOST_CLIP_MAX);
	uint32 lastCount = 0;
	bool first = true;
	char* lastFromRenku = NULL;
	ssize_t lastFromRenkuLength = 0;
	if (buffer == NULL)
		return B_NO_MEMORY;

	while (sRunning) {
		snooze(300000);
		if (be_clipboard == NULL)
			continue;

		// Renku -> R5
		port_id toR5 = find_port(R5HOST_CLIP_TO_R5_PORT);
		int32 code;
		ssize_t length;
		while (toR5 >= 0 && (length = read_port_etc(toR5, &code, buffer,
				R5HOST_CLIP_MAX, B_RELATIVE_TIMEOUT, 0)) >= 0) {
			if (code != R5HOST_CLIP_CODE || !be_clipboard->Lock())
				continue;
			be_clipboard->Clear();
			BMessage* clip = be_clipboard->Data();
			if (clip != NULL)
				clip->AddData("text/plain", B_MIME_TYPE, buffer, length);
			be_clipboard->Commit();
			be_clipboard->Unlock();
			free(lastFromRenku);
			lastFromRenku = (char*)malloc(length > 0 ? length : 1);
			if (lastFromRenku != NULL)
				memcpy(lastFromRenku, buffer, length);
			lastFromRenkuLength = length;
		}

		// R5 -> Renku, when R5's clipboard changed and not by us
		uint32 count = be_clipboard->SystemCount();
		if (count == lastCount)
			continue;
		lastCount = count;
		if (first) {
			first = false;
			continue;
		}
		char* text = r5_clipboard_text(&length);
		if (text == NULL)
			continue;
		bool echo = lastFromRenku != NULL && length == lastFromRenkuLength
			&& memcmp(text, lastFromRenku, length) == 0;
		port_id toRenku = find_port(R5HOST_CLIP_TO_RENKU_PORT);
		if (!echo && toRenku >= 0) {
			write_port_etc(toRenku, R5HOST_CLIP_CODE, text, length,
				B_RELATIVE_TIMEOUT, 100000);
		}
		free(text);
	}
	free(lastFromRenku);
	free(buffer);
	return B_OK;
}


status_t
R5HostInput::Start(const char* device, void* cookie)
{
	if (atomic_add(&sStarted, 1) == 0) {
		sRunning = true;
		sThread = spawn_thread(reader_thread, "r5host input", B_FIRST_REAL_TIME_PRIORITY + 4, NULL);
		resume_thread(sThread);
		sClipThread = spawn_thread(clipboard_thread, "r5host clipboard",
			B_LOW_PRIORITY, NULL);
		resume_thread(sClipThread);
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
		wait_for_thread(sClipThread, &result);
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
