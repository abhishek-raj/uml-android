/* SPDX-License-Identifier: GPL-2.0-only */
/* Shared by the app and the UML device. The first cache line is for video. */
#define UML_HEADER 4096
#define UML_EVENTS 64
#define UML_EVENT_SIZE 56
#define UML_DEFAULT_WIDTH 480
#define UML_DEFAULT_HEIGHT 800
#define UML_SIZE_VALID(w, h) ((w) >= 320 && (h) >= 320 && (w) <= 2160 && (h) <= 2160)
#ifdef __KERNEL__
extern int uml_width, uml_height;
#define UML_WIDTH uml_width
#define UML_HEIGHT uml_height
#else
#define UML_WIDTH UML_DEFAULT_WIDTH
#define UML_HEIGHT UML_DEFAULT_HEIGHT
#endif
#define UML_WIDTH_MM 68
#define UML_HEIGHT_MM 113
#define UML_FRAME_SIZE (UML_WIDTH * UML_HEIGHT * 4)
#define UML_VIDEO_SIZE (UML_HEADER + 3 * UML_FRAME_SIZE)
#define UML_DIRTY 4
#define UML_FRONT 1
#define UML_BACK 2

struct uml_mailbox {
	/* Only the middle slot changes hands. Initial slots: middle 0, front 1, back 2. */
	unsigned int middle;
	unsigned int front;
	/* Set by the GPU producer before publishing each slot. */
	unsigned int hardware[3];
	unsigned int disable_hardware;
	unsigned int width, height;
	unsigned char padding[32];
	unsigned int head, tail;
	char events[UML_EVENTS][UML_EVENT_SIZE];
};

#ifdef __KERNEL__
struct device;
void uml_memory_pressure(void);
/* Draws the next frame and shows it. Fails unless the host uses three frames. */
int uml_display_publish(void (*draw)(void *frame, void *data), void *data);
/* Takes one event of at most UML_EVENT_SIZE bytes, if there is one. */
bool uml_input_next(char *event);
/* Gives the host at most 4096 bytes. Never waits: returns -EAGAIN if it has no room. */
int uml_sound_write(const void *samples, int len);
/* Adds the desktop's sound card. */
int uml_sound_init(struct device *parent);
/* Calls wake, from an interrupt, whenever there may be new events. */
void uml_input_attach(void (*wake)(void));
#endif
