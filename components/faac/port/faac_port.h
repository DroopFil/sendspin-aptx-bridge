/*
 * Forced include of every FAAC source in this build: FAAC's allocation
 * macros (AllocMemory, AllocBuffer, AllocTable and their frees, the classes
 * of patch 0001, and AllocArray of patch 0010) go to the project's allocator
 * in faac_port.c. W, the arrays and B come from the blocks the wrapper
 * (aac_enc.c) owns, handed out in order during the library's open; T is one
 * heap block per build of the shared tables.
 */

#ifndef FAAC_PORT_H
#define FAAC_PORT_H

#include <stddef.h>

enum { FAAC_PORT_W = 0, FAAC_PORT_B = 1, FAAC_PORT_T = 2, FAAC_PORT_A = 3, FAAC_PORT_CLASSES = 4 };

void *faac_port_alloc(int cls, size_t size);
void faac_port_free(int cls, void *block);

#define AllocMemory(size)  faac_port_alloc(FAAC_PORT_W, (size))
#define FreeMemory(block)  faac_port_free(FAAC_PORT_W, (block))
#define AllocBuffer(size)  faac_port_alloc(FAAC_PORT_B, (size))
#define FreeBuffer(block)  faac_port_free(FAAC_PORT_B, (block))
#define AllocTable(size)   faac_port_alloc(FAAC_PORT_T, (size))
#define FreeTable(block)   faac_port_free(FAAC_PORT_T, (block))
#define AllocArray(size)   faac_port_alloc(FAAC_PORT_A, (size))
#define FreeArray(block)   faac_port_free(FAAC_PORT_A, (block))

#endif
