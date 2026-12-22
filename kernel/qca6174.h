/* QCA6174 802.11ac PCIe driver for PatchworkOS. */

#ifndef PATCHWORK_QCA6174_H
#define PATCHWORK_QCA6174_H

#include "../include/bootinfo.h"

/* Kernel entry points. */
int qca6174_init(void);
int qca6174_present(void);
int qca6174_info(UINT64 *out);

#endif
