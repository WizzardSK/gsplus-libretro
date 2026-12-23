/* GSplus libretro core: the KEGS emulator driven by a libretro frontend.
 *
 * This file stands in for sdl_driver.c and sdl_snd_driver.c: the core is
 * built with SDL_AUDIO and SDL_INPUT, so sound_driver.c hands its samples to
 * sdl_send_audio() and paddles.c asks joystick_update() for the joystick;
 * both are answered here from the frontend instead of SDL. One retro_run()
 * is one run_16ms(), one IIgs video frame (run_16ms does not sleep in this
 * build, the frontend paces it).
 *
 * Content is a disk image (.2mg .po .hdv .dsk .do .nib .woz ...), put in the
 * drive its size fits, or a config.kegs-style file (.kegs, or GSplus's
 * config.txt as eXoAppleIIGS ships them) naming the image in each drive:
 * relative paths there are taken from the file's own folder, and its ROM
 * path picks ROM 01 or ROM 03 from the system folder. The core writes the
 * config.kegs KEGS runs with into saves/gsplus/. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <sys/stat.h>
#include <dirent.h>

#include "defc.h"
#include "libretro.h"
#include "libretro_vfs.h"
#include "state.h"

#ifdef _WIN32
# include <direct.h>
# define mkdir(p, m) _mkdir(p)
/* mingw has no lstat(); the core declares it (as windriver.c and
 * sdl_driver.c supply it there) */
int
lstat(const char *path, struct stat *bufptr)
{
	return stat(path, bufptr);
}
#endif

#define GSP_MAX_W	1280
#define GSP_MAX_H	1024
#define GSP_FPS		60.0
#define GSP_RATE	48000

extern int g_preferred_rate;
extern int g_joystick_native_type1;
extern int g_paddle_buttons;
extern int g_paddle_val[4];
extern int g_status_enable;
extern int g_adb_mainwin_has_focus;
extern char g_config_kegs_name[1024];
extern int g_limit_speed;
extern int g_zip_speed_mhz;
extern int g_video_line_update_interval;
extern int g_video_center_a2;
extern int g_user_page2_shadow;
extern int g_adb_swap_command_option;
extern int g_joystick_type;
extern int g_swap_paddles;
extern int g_invert_paddles;
extern int g_config_control_panel;

static retro_environment_t environ_cb;
static retro_video_refresh_t video_cb;
static retro_audio_sample_batch_t audio_batch_cb;
static retro_input_poll_t input_poll_cb;
static retro_input_state_t input_state_cb;
static retro_log_printf_t log_cb;

static word32 *g_fb;
static int g_fb_w = 704, g_fb_h = 462;
static Kimage *g_km;
static int g_started;

static int16_t *g_snd;
static size_t g_snd_frames, g_snd_cap;

static int g_mouse_buttons;

static void
lr_log(enum retro_log_level level, const char *fmt, ...)
{
	char	buf[1024];
	va_list	ap;

	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if(log_cb) {
		log_cb(level, "[GSplus] %s", buf);
	} else {
		fprintf(stderr, "[GSplus] %s", buf);
	}
}

/* ---------------------------------------------------------------------- */
/* Sound: sound_driver.c pushes stereo S16 samples here (SDL_AUDIO).       */

void
sdl_snd_init(word32 *shmaddr)
{
	(void)shmaddr;
	sound_set_audio_rate(g_preferred_rate);
}

int
sdl_send_audio(byte *ptr, int size)
{
	size_t	frames = (size_t)size / 4;

	if(g_snd_frames + frames > g_snd_cap) {
		size_t cap = (g_snd_frames + frames) * 2;
		int16_t *n = realloc(g_snd, cap * 4);
		if(!n) {
			return size;
		}
		g_snd = n;
		g_snd_cap = cap;
	}
	memcpy(&g_snd[g_snd_frames * 2], ptr, frames * 4);
	g_snd_frames += frames;
	return size;
}

void
sdl_snd_shutdown(void)
{
}

/* ---------------------------------------------------------------------- */
/* Joystick: the RetroPad's left stick (or D-pad) and A/B (SDL_INPUT).     */

static int16_t g_pad_x, g_pad_y;
static int g_pad_buttons;

void
joystick_update_buttons(void)
{
	g_paddle_buttons = (g_paddle_buttons & ~3) | g_pad_buttons;
}

void
joystick_update(dword64 dfcyc)
{
	int	i;

	for(i = 0; i < 4; i++) {
		g_paddle_val[i] = 32767;
	}
	g_paddle_buttons = 0xc;
	g_paddle_val[0] = g_pad_x;
	g_paddle_val[1] = g_pad_y;
	joystick_update_buttons();
	paddle_update_trigger_dcycs(dfcyc);
}

void
joystick_init(void)
{
	g_joystick_native_type1 = 0;	/* a joystick is there: the RetroPad */
}

static void
poll_pad(void)
{
	int16_t	x, y;
	int	b = 0;

	x = input_state_cb(0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT,
						RETRO_DEVICE_ID_ANALOG_X);
	y = input_state_cb(0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT,
						RETRO_DEVICE_ID_ANALOG_Y);
	if(input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT)) {
		x = -32768;
	} else if(input_state_cb(0, RETRO_DEVICE_JOYPAD, 0,
					RETRO_DEVICE_ID_JOYPAD_RIGHT)) {
		x = 32767;
	}
	if(input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP)) {
		y = -32768;
	} else if(input_state_cb(0, RETRO_DEVICE_JOYPAD, 0,
					RETRO_DEVICE_ID_JOYPAD_DOWN)) {
		y = 32767;
	}
	if(input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A) ||
	   input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y)) {
		b |= 1;
	}
	if(input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B) ||
	   input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X)) {
		b |= 2;
	}
	g_pad_x = x;
	g_pad_y = y;
	g_pad_buttons = b;
}

/* ---------------------------------------------------------------------- */
/* Mouse: relative motion (adb_update_mouse's 0x1000 = deltas).            */

static void
poll_mouse(void)
{
	int	dx, dy, b = 0;

	dx = input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_X);
	dy = input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_Y);
	if(input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_LEFT)) {
		b |= 1;
	}
	if(input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_RIGHT)) {
		b |= 4;
	}
	if(dx || dy || b != g_mouse_buttons) {
		adb_update_mouse(g_km, dx, dy, b, 0x1000 | 7);
		g_mouse_buttons = b;
	}
}

/* ---------------------------------------------------------------------- */
/* Keyboard: RETROK -> ADB key code (the table of sdl_driver.c).           */

static const struct { unsigned rk; int a2; } g_keymap[] = {
	{ RETROK_ESCAPE, 0x35 },
	{ RETROK_F1, 0x7a }, { RETROK_F2, 0x78 }, { RETROK_F3, 0x63 },
	{ RETROK_F4, 0x76 }, { RETROK_F5, 0x60 }, { RETROK_F6, 0x61 },
	{ RETROK_F7, 0x62 }, { RETROK_F8, 0x64 }, { RETROK_F9, 0x65 },
	{ RETROK_F10, 0x6d }, { RETROK_F11, 0x67 }, { RETROK_F12, 0x6f },
	{ RETROK_F13, 0x69 }, { RETROK_F14, 0x6b }, { RETROK_F15, 0x71 },
	{ RETROK_PAUSE, 0x7f },
	{ RETROK_BACKQUOTE, 0x32 },
	{ RETROK_1, 0x12 }, { RETROK_2, 0x13 }, { RETROK_3, 0x14 },
	{ RETROK_4, 0x15 }, { RETROK_5, 0x17 }, { RETROK_6, 0x16 },
	{ RETROK_7, 0x1a }, { RETROK_8, 0x1c }, { RETROK_9, 0x19 },
	{ RETROK_0, 0x1d }, { RETROK_MINUS, 0x1b }, { RETROK_EQUALS, 0x18 },
	{ RETROK_BACKSPACE, 0x33 },
	{ RETROK_INSERT, 0x72 }, { RETROK_HOME, 0x73 }, { RETROK_PAGEUP, 0x74 },
	{ RETROK_TAB, 0x30 },
	{ RETROK_q, 0x0c }, { RETROK_w, 0x0d }, { RETROK_e, 0x0e },
	{ RETROK_r, 0x0f }, { RETROK_t, 0x11 }, { RETROK_y, 0x10 },
	{ RETROK_u, 0x20 }, { RETROK_i, 0x22 }, { RETROK_o, 0x1f },
	{ RETROK_p, 0x23 }, { RETROK_LEFTBRACKET, 0x21 },
	{ RETROK_RIGHTBRACKET, 0x1e }, { RETROK_BACKSLASH, 0x2a },
	{ RETROK_DELETE, 0x75 }, { RETROK_END, 0x77 }, { RETROK_PAGEDOWN, 0x79 },
	{ RETROK_CAPSLOCK, 0x39 },
	{ RETROK_a, 0x00 }, { RETROK_s, 0x01 }, { RETROK_d, 0x02 },
	{ RETROK_f, 0x03 }, { RETROK_g, 0x05 }, { RETROK_h, 0x04 },
	{ RETROK_j, 0x26 }, { RETROK_k, 0x28 }, { RETROK_l, 0x25 },
	{ RETROK_SEMICOLON, 0x29 }, { RETROK_QUOTE, 0x27 },
	{ RETROK_RETURN, 0x24 },
	{ RETROK_LSHIFT, 0x38 }, { RETROK_RSHIFT, 0x38 },
	{ RETROK_z, 0x06 }, { RETROK_x, 0x07 }, { RETROK_c, 0x08 },
	{ RETROK_v, 0x09 }, { RETROK_b, 0x0b }, { RETROK_n, 0x2d },
	{ RETROK_m, 0x2e }, { RETROK_COMMA, 0x2b }, { RETROK_PERIOD, 0x2f },
	{ RETROK_SLASH, 0x2c }, { RETROK_UP, 0x3e },
	{ RETROK_LCTRL, 0x36 }, { RETROK_RCTRL, 0x36 },
	{ RETROK_LALT, 0x3a }, { RETROK_RALT, 0x3a },
	{ RETROK_LSUPER, 0x37 }, { RETROK_RSUPER, 0x37 },
	{ RETROK_LMETA, 0x37 }, { RETROK_RMETA, 0x37 },
	{ RETROK_SPACE, 0x31 },
	{ RETROK_LEFT, 0x3b }, { RETROK_DOWN, 0x3d }, { RETROK_RIGHT, 0x3c },
	{ RETROK_NUMLOCK, 0x47 }, { RETROK_KP_EQUALS, 0x51 },
	{ RETROK_KP_DIVIDE, 0x4b }, { RETROK_KP_MULTIPLY, 0x43 },
	{ RETROK_KP7, 0x59 }, { RETROK_KP8, 0x5b }, { RETROK_KP9, 0x5c },
	{ RETROK_KP_MINUS, 0x4e }, { RETROK_KP4, 0x56 }, { RETROK_KP5, 0x57 },
	{ RETROK_KP6, 0x58 }, { RETROK_KP_PLUS, 0x45 }, { RETROK_KP1, 0x53 },
	{ RETROK_KP2, 0x54 }, { RETROK_KP3, 0x55 }, { RETROK_KP0, 0x52 },
	{ RETROK_KP_PERIOD, 0x41 }, { RETROK_KP_ENTER, 0x4c },
};

static void RETRO_CALLCONV
keyboard_cb(bool down, unsigned keycode, uint32_t character,
						uint16_t key_modifiers)
{
	word32	c025 = 0;
	size_t	i;

	(void)character;
	if(!g_started) {
		return;
	}
	if(key_modifiers & RETROKMOD_SHIFT) { c025 |= 1; }
	if(key_modifiers & RETROKMOD_CTRL) { c025 |= 2; }
	if(key_modifiers & RETROKMOD_CAPSLOCK) { c025 |= 4; }
	adb_update_c025_mask(g_km, c025, 7);
	for(i = 0; i < sizeof(g_keymap) / sizeof(g_keymap[0]); i++) {
		if(g_keymap[i].rk == keycode) {
			adb_physical_key_update(g_km, g_keymap[i].a2, 0, !down);
			return;
		}
	}
}

/* ---------------------------------------------------------------------- */
/* Core options: everything the KEGS F4 panel set that matters here (the   */
/* panel itself is gone in this build).                                    */

static struct retro_core_option_v2_category g_opt_cats[] = {
	{ "system", "System", "Apple IIgs model, memory and speed." },
	{ "video", "Video", "How the IIgs picture is drawn." },
	{ "input", "Input", "Keyboard and joystick." },
	{ 0, 0, 0 },
};

static struct retro_core_option_v2_definition g_opt_defs[] = {
	{ "gsplus_rom", "ROM Version", 0,
		"The IIgs ROM: ROM 03 (system/gsplus/ROM.03) or ROM 01 (ROM.01). Auto takes the one the content's configuration names, else ROM 03. Applies when the content is restarted.",
		0, "system",
		{ { "auto", "Auto" }, { "rom03", "ROM 03" }, { "rom01", "ROM 01" },
		  { 0, 0 } }, "auto" },
	{ "gsplus_ram", "Expansion Memory", 0,
		"Memory on the expansion card, on top of the 1 MB (ROM 03) or 256 KB (ROM 01) on the board. Content Default keeps what the content's configuration sets (8 MB without one). Applies when the content is restarted.",
		0, "system",
		{ { "auto", "Content Default" }, { "0", "None" }, { "1", "1 MB" },
		  { "2", "2 MB" }, { "3", "3 MB" }, { "4", "4 MB" }, { "6", "6 MB" },
		  { "8", "8 MB" }, { "10", "10 MB" }, { "12", "12 MB" },
		  { "14", "14 MB" }, { 0, 0 } }, "auto" },
	{ "gsplus_speed", "CPU Speed", 0,
		"Fastest speed the IIgs may run at: 1 MHz (Apple II), 2.8 MHz (a stock IIgs), 8 MHz or faster with the ZipGS accelerator, or Unlimited. Content Default keeps what the content's configuration sets (ZipGS without one).",
		0, "system",
		{ { "auto", "Content Default" }, { "1", "1.0 MHz" }, { "2", "2.8 MHz" },
		  { "3", "ZipGS" }, { "0", "Unlimited" }, { 0, 0 } }, "auto" },
	{ "gsplus_zip_speed", "ZipGS Speed", 0,
		"Speed of the ZipGS accelerator, when CPU Speed allows it.",
		0, "system",
		{ { "auto", "Content Default" }, { "8", "8 MHz" }, { "16", "16 MHz" },
		  { "32", "32 MHz" }, { "64", "64 MHz" }, { "128", "128 MHz" },
		  { 0, 0 } }, "auto" },
	{ "gsplus_page2_shadow", "Text Page 2 Shadow", 0,
		"Shadow text page 2 on ROM 01 as well (ROM 01 hardware does not). Some programs written for ROM 03 need it.",
		0, "system",
		{ { "enabled", 0 }, { "disabled", 0 }, { 0, 0 } }, "enabled" },
	{ "gsplus_3200", "3200 Color Mode", 0,
		"Redraw the screen every line so pictures that change the palette per line (3200 colors) show right. Auto does so when the host is fast enough; Off redraws every 8 lines.",
		0, "video",
		{ { "0", "Auto" }, { "1", "Full" }, { "8", "Off" }, { 0, 0 } }, "0" },
	{ "gsplus_center_a2", "Center 8-bit Video Modes", 0,
		"Center the 560-pixel-wide Apple II modes (text, lores, hires) in the 640-pixel IIgs screen instead of drawing them at the left edge.",
		0, "video",
		{ { "enabled", 0 }, { "disabled", 0 }, { 0, 0 } }, "enabled" },
	{ "gsplus_open_apple", "Open-Apple Key", 0,
		"The PC key that is the IIgs Open-Apple (Command) key; the other one is Option. Alt sits where Open-Apple is on the IIgs keyboard, next to the space bar.",
		0, "input",
		{ { "alt", "Alt" }, { "super", "Windows/Super" }, { 0, 0 } }, "alt" },
	{ "gsplus_joystick", "Joystick", 0,
		"What the IIgs joystick follows: the RetroPad (left stick or D-pad, A/Y button 0, B/X button 1), the mouse, or the keypad (numeric keypad keys).",
		0, "input",
		{ { "retropad", "RetroPad" }, { "mouse", "Mouse" },
		  { "keypad", "Keypad" }, { 0, 0 } }, "retropad" },
	{ "gsplus_swap_paddles", "Swap Joystick X and Y", 0,
		"Swap paddle 0 and paddle 1.",
		0, "input",
		{ { "disabled", 0 }, { "enabled", 0 }, { 0, 0 } }, "disabled" },
	{ "gsplus_invert_paddles", "Invert Joystick", 0,
		"Left becomes right and up becomes down.",
		0, "input",
		{ { "disabled", 0 }, { "enabled", 0 }, { 0, 0 } }, "disabled" },
	{ 0, 0, 0, 0, 0, 0, { { 0, 0 } }, 0 },
};

static struct retro_core_options_v2 g_opts = { g_opt_cats, g_opt_defs };

static const char *
opt(const char *key)
{
	struct retro_variable var = { key, 0 };

	if(environ_cb && environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) &&
								var.value) {
		return var.value;
	}
	return "auto";
}

static int
opt_on(const char *key)
{
	return !strcmp(opt(key), "enabled");
}

static void
set_core_options(void)
{
	unsigned version = 0;

	if(environ_cb(RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION, &version) &&
								version >= 2) {
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2, &g_opts);
		return;
	}
	/* An old frontend: the plain key; first value is the default */
	{
		static struct retro_variable vars[32];
		static char buf[32][512];
		int	i, n = 0, v;

		for(i = 0; g_opt_defs[i].key && n < 31; i++) {
			const struct retro_core_option_v2_definition *d = &g_opt_defs[i];
			size_t len;
			snprintf(buf[n], sizeof(buf[n]), "%s; ", d->desc);
			len = strlen(buf[n]);
			/* default first */
			for(v = 0; d->values[v].value; v++) {
				if(!strcmp(d->values[v].value, d->default_value)) {
					len += snprintf(buf[n] + len, sizeof(buf[n]) - len,
						"%s", d->values[v].value);
				}
			}
			for(v = 0; d->values[v].value; v++) {
				if(strcmp(d->values[v].value, d->default_value)) {
					len += snprintf(buf[n] + len, sizeof(buf[n]) - len,
						"|%s", d->values[v].value);
				}
			}
			vars[n].key = d->key;
			vars[n].value = buf[n];
			n++;
		}
		vars[n].key = 0;
		vars[n].value = 0;
		environ_cb(RETRO_ENVIRONMENT_SET_VARIABLES, vars);
	}
}

/* What the content's configuration set, for the Content Default choices */
static int g_cfg_limit_speed, g_cfg_zip_speed;

static void
apply_options(void)
{
	const char *v;

	v = opt("gsplus_speed");
	g_limit_speed = strcmp(v, "auto") ? atoi(v) : g_cfg_limit_speed;
	v = opt("gsplus_zip_speed");
	g_zip_speed_mhz = strcmp(v, "auto") ? atoi(v) : g_cfg_zip_speed;
	g_user_page2_shadow = opt_on("gsplus_page2_shadow");
	v = opt("gsplus_3200");
	g_video_line_update_interval = strcmp(v, "auto") ? atoi(v) : 0;
	g_video_center_a2 = strcmp(opt("gsplus_center_a2"), "disabled") != 0;
	/* the keymap gives Alt = Option and Super = Open-Apple; KEGS swaps them
	 * (its default on Windows and Linux) */
	g_adb_swap_command_option = strcmp(opt("gsplus_open_apple"), "super") != 0;
	v = opt("gsplus_joystick");
	g_joystick_type = !strcmp(v, "mouse") ? 1 : !strcmp(v, "keypad") ? 0 : 2;
	g_swap_paddles = opt_on("gsplus_swap_paddles");
	g_invert_paddles = opt_on("gsplus_invert_paddles");
	if(g_km) {
		video_set_x_refresh_needed(g_km, 1);
	}
}

/* ---------------------------------------------------------------------- */
/* Disk control: the images of the content (its configuration's 3.5" and  */
/* 5.25" drives, an .m3u's lines, or the image itself), swapped in the     */
/* drive the first one is in.                                              */

#define GSP_MAX_IMAGES	32

static char *g_img[GSP_MAX_IMAGES];
static unsigned g_num_img, g_img_index;
static int g_img_ejected;
static int g_ctl_slot = 5, g_ctl_drive = 0;

static void
images_clear(void)
{
	unsigned i;

	for(i = 0; i < g_num_img; i++) {
		free(g_img[i]);
		g_img[i] = 0;
	}
	g_num_img = g_img_index = 0;
	g_img_ejected = 0;
	g_ctl_slot = 5;
	g_ctl_drive = 0;
}

static void
images_add(const char *path, int slot, int drive)
{
	if(g_num_img >= GSP_MAX_IMAGES || (slot != 5 && slot != 6)) {
		return;
	}
	if(g_num_img == 0) {
		g_ctl_slot = slot;
		g_ctl_drive = drive;
	}
	g_img[g_num_img++] = strdup(path);
}

static const char *drive_for(const char *path);
static void local_copy(char *path, size_t len);

/* The drive an image swapped in goes in: the content's drive if it is the
 * same kind, else drive 1 of the kind it is */
static void
image_target(const char *path, int *slot, int *drive)
{
	int	s = drive_for(path)[1] - '0';

	if(s == 7) {
		s = g_ctl_slot;
	}
	*slot = s;
	*drive = (s == g_ctl_slot) ? g_ctl_drive : 0;
}

static bool RETRO_CALLCONV
dc_set_eject_state(bool ejected)
{
	int	slot, drive;

	if(ejected == (bool)g_img_ejected) {
		return true;
	}
	if(g_img_index < g_num_img) {
		image_target(g_img[g_img_index], &slot, &drive);
		if(ejected) {
			iwm_eject_disk_by_num(slot, drive);
		} else {
			insert_disk(slot, drive, g_img[g_img_index], 0, 0, -1, 0);
		}
	}
	g_img_ejected = ejected;
	return true;
}

static bool RETRO_CALLCONV dc_get_eject_state(void) { return g_img_ejected; }
static unsigned RETRO_CALLCONV dc_get_image_index(void) { return g_img_index; }
static unsigned RETRO_CALLCONV dc_get_num_images(void) { return g_num_img; }

static bool RETRO_CALLCONV
dc_set_image_index(unsigned index)
{
	if(!g_img_ejected) {
		return false;
	}
	g_img_index = index;	/* == g_num_img: no disk */
	return index <= g_num_img;
}

static bool RETRO_CALLCONV
dc_replace_image_index(unsigned index, const struct retro_game_info *info)
{
	char	path[4096];

	if(index >= g_num_img) {
		return false;
	}
	if(!info || !info->path) {
		free(g_img[index]);
		memmove(&g_img[index], &g_img[index + 1],
				(g_num_img - index - 1) * sizeof(g_img[0]));
		g_num_img--;
		if(g_img_index > index) {
			g_img_index--;
		}
		return true;
	}
	snprintf(path, sizeof(path), "%s", info->path);
	local_copy(path, sizeof(path));
	free(g_img[index]);
	g_img[index] = strdup(path);
	return true;
}

static bool RETRO_CALLCONV
dc_add_image_index(void)
{
	if(g_num_img >= GSP_MAX_IMAGES) {
		return false;
	}
	g_img[g_num_img++] = strdup("");
	return true;
}

static bool RETRO_CALLCONV
dc_set_initial_image(unsigned index, const char *path)
{
	(void)index; (void)path;
	return false;
}

static bool RETRO_CALLCONV
dc_get_image_path(unsigned index, char *path, size_t len)
{
	if(index >= g_num_img || !g_img[index][0]) {
		return false;
	}
	snprintf(path, len, "%s", g_img[index]);
	return true;
}

static bool RETRO_CALLCONV
dc_get_image_label(unsigned index, char *label, size_t len)
{
	const char *base;

	if(index >= g_num_img || !g_img[index][0]) {
		return false;
	}
	base = strrchr(g_img[index], '/');
	snprintf(label, len, "%s", base ? base + 1 : g_img[index]);
	return true;
}

static struct retro_disk_control_ext_callback g_dc = {
	dc_set_eject_state, dc_get_eject_state, dc_get_image_index,
	dc_set_image_index, dc_get_num_images, dc_replace_image_index,
	dc_add_image_index, dc_set_initial_image, dc_get_image_path,
	dc_get_image_label,
};

/* ---------------------------------------------------------------------- */
/* Content -> config.kegs                                                  */

static char g_system_dir[1024], g_save_dir[1024];

static int
file_size(const char *path, long *size)
{
	struct stat st;

	if(stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
		return 0;
	}
	*size = (long)st.st_size;
	return 1;
}

static const char *
ext_of(const char *path)
{
	const char *dot = strrchr(path, '.');
	const char *slash = strrchr(path, '/');

	if(!dot || (slash && dot < slash)) {
		return "";
	}
	return dot + 1;
}

/* ROM 01 (128 KB) or ROM 03 (256 KB) from the system folder, under the
 * names KEGS and GSplus know; the other version if the one wanted is not
 * there. */
static int
find_rom(int want01, char *out, size_t outlen)
{
	static const char *names01[] = { "ROM.01", "ROM1", "ROM01", "APPLE2GS.ROM",
		"apple2gs.rom", "rom1", "rom.01", 0 };
	static const char *names03[] = { "ROM.03", "ROM3", "ROM03", "APPLE2GS.ROM2",
		"apple2gs.rom2", "rom3", "rom.03", "ROM", 0 };
	static const char *dirs[] = { "%s/gsplus/%s", "%s/kegs/%s", "%s/%s", 0 };
	const char **names;
	long	size;
	int	pass, d, n;

	for(pass = 0; pass < 2; pass++) {
		int use01 = (pass == 0) ? want01 : !want01;
		names = use01 ? names01 : names03;
		for(d = 0; dirs[d]; d++) {
			for(n = 0; names[n]; n++) {
				snprintf(out, outlen, dirs[d], g_system_dir, names[n]);
				if(file_size(out, &size) &&
				   size == (use01 ? 128 * 1024 : 256 * 1024)) {
					return 1;
				}
			}
		}
	}
	return 0;
}

static void
dir_of(const char *path, char *out, size_t outlen)
{
	const char *slash;

	snprintf(out, outlen, "%s", path);
	slash = strrchr(out, '/');
	if(slash) {
		out[slash - out] = 0;
	} else {
		snprintf(out, outlen, ".");
	}
}

/* The drive a lone image goes in: 5.25" (slot 6) up to 280 sectors, 3.5"
 * (slot 5) up to 1600 blocks, a hard disk (slot 7) above. */
static const char *
drive_for(const char *path)
{
	const char *ext = ext_of(path);
	long	size = 0;
	FILE	*f;
	byte	hdr[24];

	if(!strcasecmp(ext, "woz")) {
		/* WOZ INFO chunk: disk type 1 = 5.25", 2 = 3.5" */
		f = fopen(path, "rb");
		if(f) {
			size_t n = fread(hdr, 1, sizeof(hdr), f);
			fclose(f);
			if(n >= 22 && hdr[21] == 2) {
				return "s5d1";
			}
		}
		return "s6d1";
	}
	if(!strcasecmp(ext, "dsk") || !strcasecmp(ext, "do") ||
	   !strcasecmp(ext, "nib") || !strcasecmp(ext, "d13")) {
		return "s6d1";
	}
	if(!strcasecmp(ext, "hdv")) {
		return "s7d1";
	}
	file_size(path, &size);
	if(!strcasecmp(ext, "2mg") || !strcasecmp(ext, "2img")) {
		size -= 64;
	}
	if(size <= 143360) {
		return "s6d1";
	}
	if(size <= 819200) {
		return "s5d1";
	}
	return "s7d1";
}

static int
is_config_file(const char *path)
{
	const char *ext = ext_of(path);

	return !strcasecmp(ext, "kegs") || !strcasecmp(ext, "txt") ||
		!strcasecmp(ext, "cfg") || !strcasecmp(ext, "conf");
}

/* dir/name, or the file in dir whose name matches without case (eXo's
 * config.txt files were written on Windows: game.po for Game.po) */
static void
path_in_dir(const char *dir, const char *name, char *out, size_t outlen)
{
	struct stat st;
	DIR	*d;
	struct dirent *e;

	snprintf(out, outlen, "%s/%s", dir, name);
	if(stat(out, &st) == 0 || strchr(name, '/')) {
		return;
	}
	d = opendir(dir);
	if(!d) {
		return;
	}
	while((e = readdir(d)) != 0) {
		if(!strcasecmp(e->d_name, name)) {
			snprintf(out, outlen, "%s/%s", dir, e->d_name);
			break;
		}
	}
	closedir(d);
}

/* An image at a path only RetroArch opens (Android's saf://) is copied into
 * the save directory once, as KEGS reads and writes images through
 * descriptors: path becomes the copy's, which keeps what the Apple IIgs
 * writes to it */
static void
local_copy(char *path, size_t len)
{
	char	dst[1100], buf[65536];
	const char *base;
	struct stat st;
	FILE	*in, *out;
	size_t	n;
	int	ok;

	if(!content_is_frontend(path)) {
		return;
	}
	base = strrchr(path, '/');
	base = base ? base + 1 : path;
	snprintf(dst, sizeof(dst), "%s/gsplus/%s", g_save_dir, base);
	if(stat(dst, &st) != 0) {
		in = content_fopen(path, "rb");
		if(!in) {
			lr_log(RETRO_LOG_ERROR, "Cannot open %s\n", path);
			return;
		}
		out = fopen(dst, "wb");
		ok = out != 0;
		while(ok && (n = fread(buf, 1, sizeof(buf), in)) > 0) {
			ok = fwrite(buf, 1, n, out) == n;
		}
		fclose(in);
		if(out && fclose(out)) {
			ok = 0;
		}
		if(!ok) {
			lr_log(RETRO_LOG_ERROR, "Cannot copy %s to %s\n", path, dst);
			remove(dst);
			return;
		}
	}
	snprintf(path, len, "%s", dst);
}

static int
write_config(const char *content)
{
	char	dir[1024], rom[1024], line[4096], val[4096], cfgdir[1100];
	const char *base;
	FILE	*in, *out;
	char	*bram;
	size_t	bram_len;
	int	want01 = 0, have_rom;

	snprintf(cfgdir, sizeof(cfgdir), "%s/gsplus", g_save_dir);
	mkdir(cfgdir, 0777);
	images_clear();
	if(!content) {
		snprintf(g_config_kegs_name, sizeof(g_config_kegs_name),
						"%s/config.kegs", cfgdir);
		snprintf(dir, sizeof(dir), ".");
	} else {
		base = strrchr(content, '/');
		base = base ? base + 1 : content;
		snprintf(g_config_kegs_name, sizeof(g_config_kegs_name),
						"%s/%s.kegs", cfgdir, base);
		dir_of(content, dir, sizeof(dir));
	}

	if(content && is_config_file(content)) {
		/* The ROM version the file names (GSplus\ROM1 -> ROM 01) */
		in = content_fopen(content, "r");
		if(!in) {
			lr_log(RETRO_LOG_ERROR, "Cannot open %s\n", content);
			return 0;
		}
		while(fgets(line, sizeof(line), in)) {
			if(!strncmp(line, "g_cfg_rom_path", 14) &&
			   (strstr(line, "ROM1") || strstr(line, "ROM.01") ||
			    strstr(line, "rom1") || strstr(line, "ROM01"))) {
				want01 = 1;
			}
		}
		fclose(in);
	}
	if(!strcmp(opt("gsplus_rom"), "rom01")) {
		want01 = 1;
	} else if(!strcmp(opt("gsplus_rom"), "rom03")) {
		want01 = 0;
	}
	have_rom = find_rom(want01, rom, sizeof(rom));
	if(!have_rom) {
		lr_log(RETRO_LOG_ERROR, "No Apple IIgs ROM (ROM.03 or ROM.01) "
			"in %s/gsplus\n", g_system_dir);
		return 0;
	}

	/* The battery RAM (the Control Panel's settings) KEGS saved in the
	 * last run's file goes into the new one */
	bram = 0;
	bram_len = 0;
	in = fopen(g_config_kegs_name, "r");
	if(in) {
		while(fgets(line, sizeof(line), in)) {
			if(!strncmp(line, "bram", 4)) {
				size_t len = strlen(line);
				char *n = realloc(bram, bram_len + len + 1);
				if(!n) {
					break;
				}
				bram = n;
				memcpy(bram + bram_len, line, len + 1);
				bram_len += len;
			}
		}
		fclose(in);
	}
	out = fopen(g_config_kegs_name, "w");
	if(!out) {
		lr_log(RETRO_LOG_ERROR, "Cannot write %s\n", g_config_kegs_name);
		free(bram);
		return 0;
	}
	fprintf(out, "# written by the GSplus libretro core for %s\n",
					content ? content : "no content");
	fprintf(out, "g_cfg_rom_path = %s\n", rom);
	if(!content) {
		/* nothing in the drives */
	} else if(!strcasecmp(ext_of(content), "m3u")) {
		/* one image per line, relative to the playlist; the first one
		 * goes in */
		in = content_fopen(content, "r");
		while(in && fgets(line, sizeof(line), in)) {
			size_t len = strlen(line);
			char *v = line, *s;
			while(len && (line[len - 1] == '\n' || line[len - 1] == '\r' ||
				      line[len - 1] == ' ')) {
				line[--len] = 0;
			}
			while(*v == ' ' || *v == '\t') {
				v++;
			}
			if(!*v || *v == '#') {
				continue;
			}
			for(s = v; *s; s++) {
				if(*s == '\\') {
					*s = '/';
				}
			}
			if(*v != '/') {
				path_in_dir(dir, v, val, sizeof(val));
			} else {
				snprintf(val, sizeof(val), "%s", v);
			}
			local_copy(val, sizeof(val));
			if(g_num_img == 0) {
				const char *d = drive_for(val);
				fprintf(out, "%s = %s\n", d, val);
				images_add(val, d[1] - '0', 0);
			} else {
				images_add(val, drive_for(val)[1] - '0', 0);
			}
		}
		if(in) {
			fclose(in);
		}
	} else if(is_config_file(content)) {
		in = content_fopen(content, "r");
		while(in && fgets(line, sizeof(line), in)) {
			char *p = line, *eq;
			size_t len = strlen(line);
			while(len && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
				line[--len] = 0;
			}
			if(!strncmp(line, "g_cfg_rom_path", 14)) {
				continue;
			}
			/* s5d1 = Disk 1.po: the image from the file's folder */
			if(p[0] == 's' && p[1] >= '5' && p[1] <= '7' && p[2] == 'd' &&
			   (eq = strchr(p, '=')) != 0) {
				char *v = eq + 1, *s;
				while(*v == ' ' || *v == '\t') {
					v++;
				}
				for(s = v; *s; s++) {
					if(*s == '\\') {
						*s = '/';
					}
				}
				*eq = 0;
				if(*v && *v != '/') {
					path_in_dir(dir, v, val, sizeof(val));
				} else {
					snprintf(val, sizeof(val), "%s", v);
				}
				if(*v) {
					local_copy(val, sizeof(val));
				}
				/* "s7d1 " -> "s7d1" */
				for(s = eq - 1; s >= p && (*s == ' ' || *s == '\t'); s--) {
					*s = 0;
				}
				fprintf(out, "%s = %s\n", p, val);
				if(*v) {
					images_add(val, p[1] - '0', atoi(p + 3) - 1);
				}
				continue;
			}
			fprintf(out, "%s\n", line);
		}
		if(in) {
			fclose(in);
		}
	} else {
		const char *d;
		snprintf(val, sizeof(val), "%s", content);
		local_copy(val, sizeof(val));
		d = drive_for(val);
		fprintf(out, "%s = %s\n", d, val);
		images_add(val, d[1] - '0', 0);
	}
	/* the options win over the content's configuration */
	if(strcmp(opt("gsplus_ram"), "auto")) {
		fprintf(out, "g_mem_size_exp = 0x%x\n",
					atoi(opt("gsplus_ram")) * 0x100000);
	}
	if(bram) {
		fputs(bram, out);
		free(bram);
	}
	fclose(out);
	lr_log(RETRO_LOG_INFO, "config %s, ROM %s\n", g_config_kegs_name, rom);
	return 1;
}

/* ---------------------------------------------------------------------- */
/* libretro API                                                            */

void
retro_set_environment(retro_environment_t cb)
{
	struct retro_log_callback logging;
	bool	no_content = false;

	environ_cb = cb;
	if(cb(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &logging)) {
		log_cb = logging.log;
	}
	cb(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &no_content);
	set_core_options();
	/* content at a path only RetroArch opens (Android's saf://) is read
	 * through its VFS */
	content_vfs_init(cb);
}

void retro_set_video_refresh(retro_video_refresh_t cb) { video_cb = cb; }
void retro_set_audio_sample(retro_audio_sample_t cb) { (void)cb; }
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { audio_batch_cb = cb; }
void retro_set_input_poll(retro_input_poll_t cb) { input_poll_cb = cb; }
void retro_set_input_state(retro_input_state_t cb) { input_state_cb = cb; }

unsigned retro_api_version(void) { return RETRO_API_VERSION; }

void
retro_get_system_info(struct retro_system_info *info)
{
	memset(info, 0, sizeof(*info));
	info->library_name = "GSplus";
#ifdef GSPLUS_VERSION_STR
	info->library_version = GSPLUS_VERSION_STR;
#else
	info->library_version = "1.38";
#endif
	info->valid_extensions = "2mg|2img|po|hdv|dsk|do|nib|d13|woz|m3u|kegs|txt|cfg";
	info->need_fullpath = true;
	info->block_extract = false;
}

void
retro_get_system_av_info(struct retro_system_av_info *info)
{
	memset(info, 0, sizeof(*info));
	info->geometry.base_width = g_fb_w;
	info->geometry.base_height = g_fb_h;
	info->geometry.max_width = GSP_MAX_W;
	info->geometry.max_height = GSP_MAX_H;
	info->geometry.aspect_ratio = 4.0f / 3.0f;
	info->timing.fps = GSP_FPS;
	info->timing.sample_rate = GSP_RATE;
}

void
retro_init(void)
{
	const char *dir = 0;

	if(environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &dir) && dir) {
		snprintf(g_system_dir, sizeof(g_system_dir), "%s", dir);
	} else {
		snprintf(g_system_dir, sizeof(g_system_dir), ".");
	}
	dir = 0;
	if(environ_cb(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY, &dir) && dir) {
		snprintf(g_save_dir, sizeof(g_save_dir), "%s", dir);
	} else {
		snprintf(g_save_dir, sizeof(g_save_dir), "%s", g_system_dir);
	}
	g_fb = calloc((size_t)GSP_MAX_W * GSP_MAX_H, sizeof(word32));
}

void
retro_deinit(void)
{
	free(g_fb);
	g_fb = 0;
	free(g_snd);
	g_snd = 0;
	g_snd_cap = g_snd_frames = 0;
}

void retro_set_controller_port_device(unsigned port, unsigned device) { (void)port; (void)device; }

void
retro_reset(void)
{
	if(g_started) {
		do_reset();
	}
}

bool
retro_load_game(const struct retro_game_info *game)
{
	enum retro_pixel_format fmt = RETRO_PIXEL_FORMAT_XRGB8888;
	struct retro_keyboard_callback kb = { keyboard_cb };
	static char *argv[] = { "gsplus", 0 };
	static const struct retro_input_descriptor desc[] = {
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "Joystick Left" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "Joystick Up" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "Joystick Down" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "Joystick Right" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "Button 0" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "Button 1" },
		{ 0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X, "Joystick X" },
		{ 0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y, "Joystick Y" },
		{ 0, 0, 0, 0, 0 },
	};
	int	w, h;

	if(!environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt)) {
		lr_log(RETRO_LOG_ERROR, "XRGB8888 is not supported\n");
		return false;
	}
	environ_cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, (void *)desc);
	environ_cb(RETRO_ENVIRONMENT_SET_KEYBOARD_CALLBACK, &kb);

	if(!write_config((game && game->path) ? game->path : 0)) {
		return false;
	}
	environ_cb(RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE, &g_dc);

	g_preferred_rate = GSP_RATE;
	if(parse_argv(1, argv, 1)) {
		return false;
	}
	if(kegs_init(32, GSP_MAX_W, GSP_MAX_H, 0)) {
		lr_log(RETRO_LOG_ERROR, "kegs_init failed\n");
		return false;
	}

	g_km = video_get_kimage(0);
	video_set_red_mask(0xff0000);
	video_set_green_mask(0x00ff00);
	video_set_blue_mask(0x0000ff);
	video_set_alpha_mask(0xff000000);
	video_set_palette();
	g_status_enable = 0;
	video_update_status_enable(g_km);
	w = video_get_x_width(g_km);
	h = video_get_x_height(g_km);
	video_update_scale(g_km, w, h, 1);
	video_set_active(g_km, 1);
	video_set_x_refresh_needed(g_km, 1);
	g_fb_w = w;
	g_fb_h = h;
	g_adb_mainwin_has_focus = 1;
	if(g_config_control_panel) {
		/* KEGS wants its configuration panel: the ROM did not load */
		lr_log(RETRO_LOG_ERROR, "The ROM did not load\n");
		return false;
	}
	g_cfg_limit_speed = g_limit_speed;
	g_cfg_zip_speed = g_zip_speed_mhz;
	apply_options();
	g_started = 1;
	return true;
}

bool
retro_load_game_special(unsigned type, const struct retro_game_info *info,
								size_t num)
{
	(void)type; (void)info; (void)num;
	return false;
}

void
retro_unload_game(void)
{
	g_started = 0;
	images_clear();
}

unsigned retro_get_region(void) { return RETRO_REGION_NTSC; }

void
retro_run(void)
{
	Change_rect rect;
	int	i, w, h;

	{
		bool updated = false;
		if(environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &updated) &&
								updated) {
			apply_options();
		}
	}
	input_poll_cb();
	poll_pad();
	poll_mouse();

	g_snd_frames = 0;
	run_16ms();

	if(video_change_aspect_needed(g_km, g_fb_w, g_fb_h)) {
		w = video_get_x_width(g_km);
		h = video_get_x_height(g_km);
		if(w > GSP_MAX_W) { w = GSP_MAX_W; }
		if(h > GSP_MAX_H) { h = GSP_MAX_H; }
		video_update_scale(g_km, w, h, 1);
		video_set_x_refresh_needed(g_km, 1);
		g_fb_w = w;
		g_fb_h = h;
		{
			struct retro_game_geometry geom = { (unsigned)w,
				(unsigned)h, GSP_MAX_W, GSP_MAX_H, 4.0f / 3.0f };
			environ_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &geom);
		}
	}
	if(video_get_active(g_km)) {
		for(i = 0; i < MAX_CHANGE_RECTS; i++) {
			if(!video_out_data(g_fb, g_km, GSP_MAX_W, &rect, i)) {
				break;
			}
		}
	}
	video_cb(g_fb, g_fb_w, g_fb_h, GSP_MAX_W * sizeof(word32));

	if(g_snd_frames && audio_batch_cb) {
		size_t done = 0;
		while(done < g_snd_frames) {
			size_t n = audio_batch_cb(&g_snd[done * 2],
							g_snd_frames - done);
			if(!n) {
				break;
			}
			done += n;
		}
	}
}

/* ---------------------------------------------------------------------- */
/* Savestates: a header, then every module's state (libretro/state.h)      */

#define GSP_STATE_MAGIC		0x31505347	/* "GSP1" */
#define GSP_STATE_VERSION	1

extern word32 g_mem_size_total;
extern int g_rom_version;
extern int g_halt_sim;

static void
state_io(Stio *s)
{
	word32	magic = GSP_STATE_MAGIC, version = GSP_STATE_VERSION;
	word32	mem = g_mem_size_total;
	int	rom = g_rom_version;

	ST(magic); ST(version); ST(mem); ST(rom);
	if(s->mode == ST_LOAD) {
		/* another machine (ROM, memory) or format: leave this one be */
		if(magic != GSP_STATE_MAGIC || version != GSP_STATE_VERSION ||
		   mem != g_mem_size_total || rom != g_rom_version) {
			lr_log(RETRO_LOG_ERROR, "Savestate is for another "
				"machine: ROM %d, %u KB (this one: ROM %d, "
				"%u KB)\n", rom, mem >> 10, g_rom_version,
				g_mem_size_total >> 10);
			s->err = 1;
			return;
		}
	}
	sim_state(s);
	moremem_state(s);
	clock_state(s);
	paddles_state(s);
	doc_state(s);
	sound_state(s);
	mockingboard_state(s);
	iwm_state(s);
	adb_state(s);
	video_state(s);
	voc_state(s);
}

size_t
retro_serialize_size(void)
{
	Stio	s = { 0, 0, 0, ST_SIZE, 0 };

	if(!g_started) {
		return 0;
	}
	state_io(&s);
	return s.pos;
}

bool
retro_serialize(void *data, size_t size)
{
	Stio	s = { data, 0, size, ST_SAVE, 0 };

	if(!g_started) {
		return false;
	}
	state_io(&s);
	return !s.err;
}

bool
retro_unserialize(const void *data, size_t size)
{
	Stio	s = { (unsigned char *)data, 0, size, ST_LOAD, 0 };
	Stio	hdr = s;
	word32	magic, version, mem;
	int	rom;

	if(!g_started || size < 16) {
		return false;
	}
	/* the header first: a state of another machine changes nothing */
	{
		Stio *sp = &hdr;
		hdr.mode = ST_LOAD;
		st_io(sp, &magic, 4); st_io(sp, &version, 4);
		st_io(sp, &mem, 4); st_io(sp, &rom, sizeof(rom));
		if(magic != GSP_STATE_MAGIC || version != GSP_STATE_VERSION ||
		   mem != g_mem_size_total || rom != g_rom_version) {
			lr_log(RETRO_LOG_ERROR, "Savestate is for another "
				"machine or core version\n");
			return false;
		}
	}
	state_io(&s);
	if(s.err) {
		lr_log(RETRO_LOG_ERROR, "Savestate is cut short\n");
	}
	/* the memory map follows the restored switches */
	setup_pageinfo();
	g_halt_sim = 0;
	g_snd_frames = 0;
	video_set_x_refresh_needed(g_km, 1);
	return !s.err;
}
void retro_cheat_reset(void) { }
void retro_cheat_set(unsigned index, bool enabled, const char *code) { (void)index; (void)enabled; (void)code; }
void *retro_get_memory_data(unsigned id) { (void)id; return 0; }
size_t retro_get_memory_size(unsigned id) { (void)id; return 0; }
