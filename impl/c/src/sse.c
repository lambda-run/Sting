/* sse.c - Server-Sent Events framing (include/sting/http.h).
 *
 * Follows the WHATWG event-stream interpretation: lines end in CRLF, LF or
 * CR; "field: value" with one optional space after the colon; "data" lines
 * accumulate joined by "\n"; "event" sets the type; a blank line dispatches
 * (only when data was seen); lines starting with ":" are comments; "id" and
 * "retry" are irrelevant to one-shot model streams and ignored.
 */
#include "sting/http.h"

#include <string.h>

void st_sse_init(st_sse *s, size_t max_event, int (*on_event)(void *, const char *, const char *, size_t),
		 void *ud)
{
	memset(s, 0, sizeof *s);
	s->max_event = max_event ? max_event : (1u << 20);
	s->on_event = on_event;
	s->ud = ud;
}

void st_sse_free(st_sse *s)
{
	st_buf_free(&s->line);
	st_buf_free(&s->data);
}

static int dispatch(st_sse *s)
{
	if (!s->has_data) {
		s->event[0] = '\0';
		return 0;
	}
	if (s->data.n && s->data.p[s->data.n - 1] == '\n')
		s->data.n--;
	s->data.p[s->data.n] = '\0';
	int rc = s->on_event(s->ud, s->event[0] ? s->event : "message", s->data.p, s->data.n);
	st_buf_reset(&s->data);
	s->has_data = false;
	s->event[0] = '\0';
	return rc;
}

static int line(st_sse *s, const char *p, size_t n)
{
	if (!n)
		return dispatch(s);
	if (p[0] == ':')
		return 0;
	const char *colon = memchr(p, ':', n);
	size_t fn = colon ? (size_t)(colon - p) : n;
	const char *v = colon ? colon + 1 : p + n;
	size_t vn = (size_t)(p + n - v);
	if (vn && *v == ' ')
		v++, vn--;
	if (fn == 4 && !memcmp(p, "data", 4)) {
		if (s->data.n + vn + 1 > s->max_event) {
			st_seterr("sse: event larger than %zu bytes", s->max_event);
			return -1;
		}
		st_buf_put(&s->data, v, vn);
		st_buf_putc(&s->data, '\n');
		s->has_data = true;
	} else if (fn == 5 && !memcmp(p, "event", 5)) {
		size_t k = vn < sizeof s->event - 1 ? vn : sizeof s->event - 1;
		memcpy(s->event, v, k);
		s->event[k] = '\0';
	}
	return 0;
}

int st_sse_feed(st_sse *s, const char *p, size_t n)
{
	size_t i = 0;
	while (i < n) {
		if (s->saw_cr) {
			s->saw_cr = false;
			if (p[i] == '\n') {
				i++;
				continue;
			}
		}
		/* find the next line terminator */
		size_t j = i;
		while (j < n && p[j] != '\n' && p[j] != '\r')
			j++;
		if (j == n) {
			if (s->line.n + (n - i) > s->max_event) {
				st_seterr("sse: line longer than %zu bytes", s->max_event);
				return -1;
			}
			st_buf_put(&s->line, p + i, n - i);
			return 0;
		}
		int rc;
		if (s->line.n) {
			st_buf_put(&s->line, p + i, j - i);
			rc = line(s, s->line.p, s->line.n);
			st_buf_reset(&s->line);
		} else {
			rc = line(s, p + i, j - i);
		}
		if (p[j] == '\r')
			s->saw_cr = true;
		i = j + 1;
		if (rc)
			return rc;
	}
	return 0;
}
