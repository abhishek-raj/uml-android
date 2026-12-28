/* SPDX-License-Identifier: GPL-2.0-only */
/* Shared by the app and the UML device. The first cache line is for video. */
#define UML_HEADER 4096
#define UML_EVENTS 64
#define UML_EVENT_SIZE 56
#define UML_FRAME_SIZE (480 * 800 * 4)
#define UML_VIDEO_SIZE (UML_HEADER + 3 * UML_FRAME_SIZE)
#define UML_DIRTY 4
#define UML_FRONT 1
#define UML_BACK 2

struct uml_mailbox {
	/* Only the middle slot changes hands. Initial slots: middle 0, front 1, back 2. */
	unsigned int middle;
	unsigned int front;
	unsigned char padding[56];
	unsigned int head, tail;
	char events[UML_EVENTS][UML_EVENT_SIZE];
};
