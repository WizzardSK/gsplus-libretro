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

static int
write_config(const char *content)
{
	char	dir[1024], rom[1024], line[4096], val[4096], cfgdir[1100];
	const char *base;
	FILE	*in, *out;
	int	want01 = 0, have_rom;

	snprintf(cfgdir, sizeof(cfgdir), "%s/gsplus", g_save_dir);
	mkdir(cfgdir, 0777);
	base = strrchr(content, '/');
	base = base ? base + 1 : content;
	snprintf(g_config_kegs_name, sizeof(g_config_kegs_name),
						"%s/%s.kegs", cfgdir, base);
	dir_of(content, dir, sizeof(dir));

	if(is_config_file(content)) {
		/* The ROM version the file names (GSplus\ROM1 -> ROM 01) */
		in = fopen(content, "r");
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
	have_rom = find_rom(want01, rom, sizeof(rom));
	if(!have_rom) {
		lr_log(RETRO_LOG_ERROR, "No Apple IIgs ROM (ROM.03 or ROM.01) "
			"in %s/gsplus\n", g_system_dir);
		return 0;
	}

	out = fopen(g_config_kegs_name, "w");
	if(!out) {
		lr_log(RETRO_LOG_ERROR, "Cannot write %s\n", g_config_kegs_name);
		return 0;
	}
	fprintf(out, "# written by the GSplus libretro core for %s\n", content);
	fprintf(out, "g_cfg_rom_path = %s\n", rom);
	if(is_config_file(content)) {
		in = fopen(content, "r");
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
				/* "s7d1 " -> "s7d1" */
				for(s = eq - 1; s >= p && (*s == ' ' || *s == '\t'); s--) {
					*s = 0;
				}
				fprintf(out, "%s = %s\n", p, val);
				continue;
			}
			fprintf(out, "%s\n", line);
		}
		if(in) {
			fclose(in);
		}
	} else {
		fprintf(out, "%s = %s\n", drive_for(content), content);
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
	info->valid_extensions = "2mg|2img|po|hdv|dsk|do|nib|d13|woz|kegs|txt|cfg";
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

	if(game && game->path) {
		if(!write_config(game->path)) {
			return false;
		}
	} else {
		char rom[1024];
		char cfgdir[1100];
		FILE *out;
		if(!find_rom(0, rom, sizeof(rom))) {
			lr_log(RETRO_LOG_ERROR, "No Apple IIgs ROM in %s/gsplus\n",
								g_system_dir);
			return false;
		}
		snprintf(cfgdir, sizeof(cfgdir), "%s/gsplus", g_save_dir);
		mkdir(cfgdir, 0777);
		snprintf(g_config_kegs_name, sizeof(g_config_kegs_name),
						"%s/config.kegs", cfgdir);
		out = fopen(g_config_kegs_name, "a");
		if(out) {
			fclose(out);
		}
		out = fopen(g_config_kegs_name, "r");
		if(out) {
			char line[2048];
			int has = 0;
			while(fgets(line, sizeof(line), out)) {
				if(!strncmp(line, "g_cfg_rom_path", 14)) {
					has = 1;
				}
			}
			fclose(out);
			if(!has && (out = fopen(g_config_kegs_name, "a"))) {
				fprintf(out, "g_cfg_rom_path = %s\n", rom);
				fclose(out);
			}
		}
	}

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
}

unsigned retro_get_region(void) { return RETRO_REGION_NTSC; }

void
retro_run(void)
{
	Change_rect rect;
	int	i, w, h;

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

	{
		/* every 10 s: how much sound the core passed on (debug log) */
		static unsigned frames, sent;
		static int peak;
		size_t j;
		for(j = 0; j < g_snd_frames * 2; j++) {
			int v = g_snd[j] < 0 ? -g_snd[j] : g_snd[j];
			if(v > peak) {
				peak = v;
			}
		}
		sent += (unsigned)g_snd_frames;
		if(++frames >= 600) {
			lr_log(RETRO_LOG_DEBUG, "sound: %u frames in 10 s, peak %d\n",
								sent, peak);
			frames = sent = 0;
			peak = 0;
		}
	}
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

size_t retro_serialize_size(void) { return 0; }
bool retro_serialize(void *data, size_t size) { (void)data; (void)size; return false; }
bool retro_unserialize(const void *data, size_t size) { (void)data; (void)size; return false; }
void retro_cheat_reset(void) { }
void retro_cheat_set(unsigned index, bool enabled, const char *code) { (void)index; (void)enabled; (void)code; }
void *retro_get_memory_data(unsigned id) { (void)id; return 0; }
size_t retro_get_memory_size(unsigned id) { (void)id; return 0; }
