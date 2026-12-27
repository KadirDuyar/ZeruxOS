/* =============================================================================
 * ZeruX OS - DHCP (Dynamic Host Configuration Protocol) Header
 * File: kernel/include/dhcp.h
 * =============================================================================
 */

#ifndef DHCP_H
#define DHCP_H

#include <stdint.h>
#include <stdbool.h>

void dhcp_init(void);
void dhcp_discover(void);
void dhcp_stop(void);       /* sabit adrese geçildi */
void dhcp_poll(void);       /* netd çağırır: yanıt gelmezse yeniden dener */
bool dhcp_is_bound(void);

#endif /* DHCP_H */
