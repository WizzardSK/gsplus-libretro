/* GSplus libretro core: savestates.
 *
 * Each emulator module that holds machine state has a <module>_state()
 * function (at the end of its file, under __LIBRETRO__) that passes every
 * variable of that state through st_io(): the same list sizes the state,
 * writes it and reads it back, so the three cannot disagree. Pointers are
 * never written as they are (they differ between runs); the module writes
 * what they point at, or an index, and rebuilds them on load. */

#ifndef GSPLUS_LIBRETRO_STATE_H
#define GSPLUS_LIBRETRO_STATE_H

#include <stddef.h>
#include <string.h>

#define ST_SIZE		0
#define ST_SAVE		1
#define ST_LOAD		2

typedef struct {
	unsigned char *buf;
	size_t	pos;
	size_t	cap;
	int	mode;
	int	err;
} Stio;

static inline void
st_io(Stio *s, void *ptr, size_t len)
{
	if(s->err) {
		return;
	}
	if(s->mode != ST_SIZE && s->pos + len > s->cap) {
		s->err = 1;
		return;
	}
	if(s->mode == ST_SAVE) {
		memcpy(s->buf + s->pos, ptr, len);
	} else if(s->mode == ST_LOAD) {
		memcpy(ptr, s->buf + s->pos, len);
	}
	s->pos += len;
}

#define ST(var)		st_io(s, &(var), sizeof(var))

void sim_state(Stio *s);
void moremem_state(Stio *s);
void clock_state(Stio *s);
void paddles_state(Stio *s);
void doc_state(Stio *s);
void sound_state(Stio *s);
void mockingboard_state(Stio *s);
void iwm_state(Stio *s);
void adb_state(Stio *s);
void video_state(Stio *s);
void voc_state(Stio *s);

#endif
