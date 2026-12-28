/* SPDX-License-Identifier: GPL-2.0-only */
/* Shared by the app and the UML device. The first cache line is for video. */
#define UML_HEADER 4096
#define UML_EVENTS 64
#define UML_EVENT_SIZE 56

struct uml_mailbox {
	unsigned char video[64];
	unsigned int head, tail;
	char events[UML_EVENTS][UML_EVENT_SIZE];
};
