/* http:// and https:// fetcher on the launcher's NET interface (replaces cURL). */
#ifndef FETCH_PAPP_H
#define FETCH_PAPP_H
#include "utils/errors.h"
nserror fetch_papp_register(void);
#include <stdbool.h>
void fetch_papp_pause(bool pause);
#endif
