/*
 * Tick-tock (CONFIG_BRIDGE_COEX_POLICY_TICKTOCK, coex_policy_tt.c): one
 * FreeRTOS trace hook, forced into the kernel's tasks.c with -include
 * (CMakeLists.txt). It expands inside tasks.c, where the task control block
 * is defined: a core requested for the network task (ctt_tcpip_core()) is
 * written into its control block while the task is switched out, under the
 * kernel lock. Otherwise one comparison per switch-out.
 */
#pragma once
#ifndef __ASSEMBLER__
void ctt_core_req(void *tcb, void *core_id);
#define traceTASK_SWITCHED_OUT() \
    ctt_core_req((void *)pxCurrentTCBs[portGET_CORE_ID()], (void *)&pxCurrentTCBs[portGET_CORE_ID()]->xCoreID)
#endif
