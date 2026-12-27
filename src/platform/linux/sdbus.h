/* SPDX-License-Identifier: GPL-3.0-or-later */
/* sd-bus comes from systemd, elogind or basu, whichever the distro has. */
#if defined(HAVE_BASU)
#include <basu/sd-bus.h>
#elif defined(HAVE_ELOGIND)
#include <elogind/sd-bus.h>
#else
#include <systemd/sd-bus.h>
#endif
