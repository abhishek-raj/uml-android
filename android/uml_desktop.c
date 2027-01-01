// SPDX-License-Identifier: GPL-2.0-only
/*
 * Shows the app's screen and touches as an ordinary monitor and touchscreen, so
 * that a Linux desktop needs nothing special. Android uses /dev/uml-display and
 * /dev/uml-input instead, which are faster for it.
 */
#include <linux/device/faux.h>
#include <linux/init.h>
#include <linux/input/mt.h>
#include <linux/workqueue.h>
#include <drm/drm_atomic.h>
#include <drm/drm_atomic_helper.h>
#include <drm/drm_damage_helper.h>
#include <drm/drm_drv.h>
#include <drm/drm_edid.h>
#include <drm/drm_file.h>
#include <drm/drm_format_helper.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_framebuffer.h>
#include <drm/drm_gem_atomic_helper.h>
#include <drm/drm_gem_framebuffer_helper.h>
#include <drm/drm_gem_shmem_helper.h>
#include <drm/drm_managed.h>
#include <drm/drm_modeset_helper_vtables.h>
#include <drm/drm_print.h>
#include <drm/drm_probe_helper.h>
#include <drm/drm_vblank.h>
#include <drm/drm_vblank_helper.h>
#include <init.h>
#include "uml_mailbox.h"

struct desktop {
	struct drm_device drm;
	struct drm_plane plane;
	struct drm_crtc crtc;
	struct drm_encoder encoder;
	struct drm_connector connector;
};

static bool enabled __initdata, gpu_monitor __initdata;

static int __init desktop_setup(char *arg, int *add)
{
	*add = 0;
	enabled = true;
	gpu_monitor = !strcmp(arg, "=gpu");
	return 0;
}
__uml_setup("uml_desktop", desktop_setup,
"uml_desktop[=gpu]\n"
"    Offer the shared display as a DRM monitor, its input as a touchscreen, and a\n"
"    sound card. With gpu, virtio-gpu brings the monitor.\n\n");

/* Monitor */

struct picture {
	struct drm_framebuffer *fb;
	struct drm_shadow_plane_state *shadow;
};

static void draw(void *frame, void *data)
{
	struct picture *picture = data;
	struct iosys_map to = IOSYS_MAP_INIT_VADDR(frame);
	unsigned int pitch = UML_WIDTH * 4;
	struct drm_rect all = DRM_RECT_INIT(0, 0, UML_WIDTH, UML_HEIGHT);

	/* The host's frames take turns, so a frame can't build on the one before it. */
	if (!picture)
		memset(frame, 0, UML_FRAME_SIZE);
	else
		drm_fb_xrgb8888_to_abgr8888(&to, &pitch, picture->shadow->data, picture->fb,
					    &all, &picture->shadow->fmtcnv_state);
}

static int plane_check(struct drm_plane *plane, struct drm_atomic_commit *commit)
{
	struct drm_plane_state *state = drm_atomic_get_new_plane_state(commit, plane);
	struct drm_crtc_state *crtc_state = state->crtc ?
		drm_atomic_get_new_crtc_state(commit, state->crtc) : NULL;

	return drm_atomic_helper_check_plane_state(state, crtc_state, DRM_PLANE_NO_SCALING,
						   DRM_PLANE_NO_SCALING, false, false);
}

static void plane_update(struct drm_plane *plane, struct drm_atomic_commit *commit)
{
	struct drm_plane_state *state = drm_atomic_get_new_plane_state(commit, plane);
	struct picture picture = {state->fb, to_drm_shadow_plane_state(state)};
	bool on;

	if (!state->fb || !state->crtc)
		return;
	on = drm_atomic_get_new_crtc_state(commit, state->crtc)->active;
	if (uml_display_publish(draw, on ? &picture : NULL))
		drm_err(plane->dev, "cannot show a frame\n");
}

static void plane_disable(struct drm_plane *plane, struct drm_atomic_commit *commit)
{
	uml_display_publish(draw, NULL);
}

static const struct drm_plane_helper_funcs plane_helpers = {
	DRM_GEM_SHADOW_PLANE_HELPER_FUNCS,
	.atomic_check = plane_check,
	.atomic_update = plane_update,
	.atomic_disable = plane_disable,
};

static const struct drm_plane_funcs plane_funcs = {
	.update_plane = drm_atomic_helper_update_plane,
	.disable_plane = drm_atomic_helper_disable_plane,
	.destroy = drm_plane_cleanup,
	DRM_GEM_SHADOW_PLANE_FUNCS,
};

static int crtc_check(struct drm_crtc *crtc, struct drm_atomic_commit *commit)
{
	struct drm_crtc_state *state = drm_atomic_get_new_crtc_state(commit, crtc);

	return state->enable ? drm_atomic_helper_check_crtc_primary_plane(state) : 0;
}

static const struct drm_crtc_helper_funcs crtc_helpers = {
	.atomic_check = crtc_check,
	DRM_CRTC_HELPER_VBLANK_FUNCS,
};

static const struct drm_crtc_funcs crtc_funcs = {
	.reset = drm_atomic_helper_crtc_reset,
	.destroy = drm_crtc_cleanup,
	.set_config = drm_atomic_helper_set_config,
	.page_flip = drm_atomic_helper_page_flip,
	.atomic_duplicate_state = drm_atomic_helper_crtc_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_crtc_destroy_state,
	DRM_CRTC_VBLANK_TIMER_FUNCS,
};

static const struct drm_encoder_funcs encoder_funcs = {
	.destroy = drm_encoder_cleanup,
};

static int connector_modes(struct drm_connector *connector)
{
	const struct drm_display_mode mode = {
		DRM_MODE_INIT(60, UML_WIDTH, UML_HEIGHT, UML_WIDTH_MM, UML_HEIGHT_MM),
	};

	return drm_connector_helper_get_modes_fixed(connector, &mode);
}

static const struct drm_connector_helper_funcs connector_helpers = {
	.get_modes = connector_modes,
};

static const struct drm_connector_funcs connector_funcs = {
	.fill_modes = drm_helper_probe_single_connector_modes,
	.destroy = drm_connector_cleanup,
	.reset = drm_atomic_helper_connector_reset,
	.atomic_duplicate_state = drm_atomic_helper_connector_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_connector_destroy_state,
};

static const struct drm_mode_config_funcs config_funcs = {
	.fb_create = drm_gem_fb_create_with_dirty,
	.atomic_check = drm_atomic_helper_check,
	.atomic_commit = drm_atomic_helper_commit,
};

DEFINE_DRM_GEM_FOPS(desktop_fops);

static const struct drm_driver desktop_driver = {
	.driver_features = DRIVER_MODESET | DRIVER_GEM | DRIVER_ATOMIC,
	.name = "uml-desktop",
	.desc = "UML app screen",
	.major = 1,
	.fops = &desktop_fops,
	DRM_GEM_SHMEM_DRIVER_OPS,
};

static int __init monitor_init(struct device *parent)
{
	static const u32 formats[] = {DRM_FORMAT_XRGB8888};
	struct desktop *d = devm_drm_dev_alloc(parent, &desktop_driver, struct desktop, drm);
	struct drm_device *drm;
	int err;

	if (IS_ERR(d))
		return PTR_ERR(d);
	drm = &d->drm;
	err = drmm_mode_config_init(drm);
	if (err)
		return err;
	drm->mode_config.min_width = drm->mode_config.max_width = UML_WIDTH;
	drm->mode_config.min_height = drm->mode_config.max_height = UML_HEIGHT;
	drm->mode_config.preferred_depth = 24;
	drm->mode_config.funcs = &config_funcs;

	err = drm_universal_plane_init(drm, &d->plane, 0, &plane_funcs, formats,
				       ARRAY_SIZE(formats), NULL, DRM_PLANE_TYPE_PRIMARY, NULL);
	if (err)
		return err;
	drm_plane_helper_add(&d->plane, &plane_helpers);
	drm_plane_enable_fb_damage_clips(&d->plane);

	err = drm_crtc_init_with_planes(drm, &d->crtc, &d->plane, NULL, &crtc_funcs, NULL);
	if (err)
		return err;
	drm_crtc_helper_add(&d->crtc, &crtc_helpers);

	err = drm_encoder_init(drm, &d->encoder, &encoder_funcs, DRM_MODE_ENCODER_VIRTUAL, NULL);
	if (err)
		return err;
	d->encoder.possible_crtcs = drm_crtc_mask(&d->crtc);

	/* Phone desktops look for a built-in panel. */
	err = drm_connector_init(drm, &d->connector, &connector_funcs, DRM_MODE_CONNECTOR_DSI);
	if (err)
		return err;
	drm_connector_helper_add(&d->connector, &connector_helpers);
	err = drm_connector_attach_encoder(&d->connector, &d->encoder);
	if (!err)
		err = drm_vblank_init(drm, 1);
	if (err)
		return err;
	drm_mode_config_reset(drm);
	return drm_dev_register(drm, 0);
}

/* Touchscreen */

static struct input_dev *touch;
static struct input_dev *keyboard;
static struct input_dev *mouse;

static void release_keys(void)
{
	unsigned int code;

	for_each_set_bit(code, keyboard->key, KEY_CNT)
		input_report_key(keyboard, code, 0);
	input_sync(keyboard);
	input_report_key(mouse, BTN_LEFT, 0);
	input_report_key(mouse, BTN_RIGHT, 0);
	input_report_key(mouse, BTN_MIDDLE, 0);
	input_sync(mouse);
}

static void key(unsigned int code)
{
	input_report_key(touch, code, 1);
	input_sync(touch);
	input_report_key(touch, code, 0);
	input_sync(touch);
}

static void touch_event(const char *event)
{
	static bool down;
	char kind[12];
	int x = 0, y = 0, buttons = 0;
	bool press;
	int fields = sscanf(event, "%11s %d %d %d", kind, &x, &y, &buttons);

	if (fields < 1)
		return;
	if (fields == 4 && !strcmp(kind, "mouse")) {
		input_report_abs(mouse, ABS_X, clamp(x, 0, UML_WIDTH - 1));
		input_report_abs(mouse, ABS_Y, clamp(y, 0, UML_HEIGHT - 1));
		input_report_key(mouse, BTN_LEFT, buttons & 1);
		input_report_key(mouse, BTN_RIGHT, buttons & 2);
		input_report_key(mouse, BTN_MIDDLE, buttons & 4);
		input_sync(mouse);
		return;
	}
	if (fields == 3 && !strcmp(kind, "wheel")) {
		input_report_rel(mouse, REL_HWHEEL, clamp(x, -120, 120));
		input_report_rel(mouse, REL_WHEEL, clamp(y, -120, 120));
		input_sync(mouse);
		return;
	}
	if (!strcmp(kind, "key")) {
		if (fields == 3 && x >= KEY_ESC && x <= KEY_COMPOSE && (y == 0 || y == 1)) {
			input_report_key(keyboard, x, y);
			input_sync(keyboard);
		}
		return;
	}
	/* A full host queue substitutes cancel for the last event, even a key-up. */
	if (!strcmp(kind, "cancel"))
		release_keys();
	press = !strcmp(kind, "down");
	if (press || !strcmp(kind, "move")) {
		if (!press && !down)
			return;
		down = true;
		input_mt_slot(touch, 0);
		input_mt_report_slot_state(touch, MT_TOOL_FINGER, true);
		input_report_abs(touch, ABS_MT_POSITION_X, clamp(x, 0, UML_WIDTH - 1));
		input_report_abs(touch, ABS_MT_POSITION_Y, clamp(y, 0, UML_HEIGHT - 1));
	} else if (!strcmp(kind, "up") || !strcmp(kind, "cancel")) {
		if (!down)
			return;
		down = false;
		input_mt_slot(touch, 0);
		if (!strcmp(kind, "cancel")) {
			/* A palm tells the desktop to forget the touch, not to click. */
			input_mt_report_slot_state(touch, MT_TOOL_PALM, true);
			input_mt_sync_frame(touch);
			input_sync(touch);
		}
		input_mt_report_slot_inactive(touch);
	} else if (!strcmp(kind, "HOME") || !strcmp(kind, "APP_SWITCH")) {
		return key(KEY_LEFTMETA);
	} else if (!strcmp(kind, "BACK")) {
		return key(KEY_BACK);
	} else if (!strcmp(kind, "WAKEUP")) {
		return key(KEY_WAKEUP);
	} else {
		return;
	}
	input_mt_sync_frame(touch);
	input_sync(touch);
}

static void touch_drain(struct work_struct *work)
{
	char event[UML_EVENT_SIZE + 1];

	while (uml_input_next(event))
		touch_event(event);
}
static DECLARE_WORK(touch_work, touch_drain);

static void touch_wake(void)
{
	schedule_work(&touch_work);
}

static int __init touch_init(struct device *parent)
{
	int err;
	int code;

	/* Absolute coordinates keep the host and guest cursors aligned after scaling. */
	mouse = devm_input_allocate_device(parent);
	if (!mouse)
		return -ENOMEM;
	mouse->name = "UML mouse";
	mouse->id.bustype = BUS_VIRTUAL;
	input_set_abs_params(mouse, ABS_X, 0, UML_WIDTH - 1, 0, 0);
	input_set_abs_params(mouse, ABS_Y, 0, UML_HEIGHT - 1, 0, 0);
	input_set_capability(mouse, EV_KEY, BTN_LEFT);
	input_set_capability(mouse, EV_KEY, BTN_RIGHT);
	input_set_capability(mouse, EV_KEY, BTN_MIDDLE);
	input_set_capability(mouse, EV_REL, REL_WHEEL);
	input_set_capability(mouse, EV_REL, REL_HWHEEL);
	err = input_register_device(mouse);
	if (err)
		return err;

	keyboard = devm_input_allocate_device(parent);
	if (!keyboard)
		return -ENOMEM;
	keyboard->name = "UML keyboard";
	keyboard->id.bustype = BUS_VIRTUAL;
	for (code = KEY_ESC; code <= KEY_COMPOSE; code++)
		input_set_capability(keyboard, EV_KEY, code);
	err = input_register_device(keyboard);
	if (err)
		return err;

	touch = devm_input_allocate_device(parent);
	if (!touch)
		return -ENOMEM;
	touch->name = "UML touchscreen";
	touch->id.bustype = BUS_VIRTUAL;
	input_set_capability(touch, EV_KEY, KEY_LEFTMETA);
	input_set_capability(touch, EV_KEY, KEY_BACK);
	input_set_capability(touch, EV_KEY, KEY_WAKEUP);
	input_set_abs_params(touch, ABS_MT_POSITION_X, 0, UML_WIDTH - 1, 0, 0);
	input_set_abs_params(touch, ABS_MT_POSITION_Y, 0, UML_HEIGHT - 1, 0, 0);
	input_set_abs_params(touch, ABS_MT_TOOL_TYPE, 0, MT_TOOL_MAX, 0, 0);
	input_abs_set_res(touch, ABS_MT_POSITION_X, UML_WIDTH / UML_WIDTH_MM);
	input_abs_set_res(touch, ABS_MT_POSITION_Y, UML_HEIGHT / UML_HEIGHT_MM);
	err = input_mt_init_slots(touch, 1, INPUT_MT_DIRECT);
	if (!err)
		err = input_register_device(touch);
	if (!err)
		uml_input_attach(touch_wake);
	return err;
}

static int __init desktop_init(void)
{
	struct faux_device *parent;
	int err;

	if (!enabled)
		return 0;
	parent = faux_device_create("uml-desktop", NULL, NULL);
	if (!parent)
		return -ENODEV;
	err = gpu_monitor ? 0 : monitor_init(&parent->dev);
	if (err)
		pr_err("uml-desktop: no monitor: %d\n", err);
	err = touch_init(&parent->dev);
	if (err)
		pr_err("uml-desktop: no touchscreen: %d\n", err);
	err = IS_ENABLED(CONFIG_UML_DESKTOP_SOUND) ? uml_sound_init(&parent->dev) : 0;
	if (err)
		pr_err("uml-desktop: no sound card: %d\n", err);
	return 0;
}
late_initcall(desktop_init);
