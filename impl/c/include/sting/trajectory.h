#ifndef STING_TRAJECTORY_H
#define STING_TRAJECTORY_H
#include "sting/types.h"
typedef struct st_trajectory st_trajectory;
/* Creates a private directory if absent; rejects symlinks and non-private dirs. */
st_trajectory *st_trajectory_open(const char *dir, const char *model, st_str task);
int st_trajectory_event(st_trajectory *t, const st_envelope *event);
void st_trajectory_cancel(st_trajectory *t);
int st_trajectory_finish(st_trajectory *t, const char *state, const char *detail, bool incomplete);
void st_trajectory_free(st_trajectory *t);
#endif
