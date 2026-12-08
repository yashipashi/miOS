// mapple android-compat (Darwin): bionic_tls.h only needs the type for buffer sizing.
#pragma once
#include <stdio.h>
struct mntent { char *mnt_fsname, *mnt_dir, *mnt_type, *mnt_opts; int mnt_freq, mnt_passno; };
