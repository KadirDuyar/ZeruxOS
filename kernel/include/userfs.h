/* =============================================================================
 * ZeruX OS — RAM User Filesystem Header
 * File: kernel/include/userfs.h
 * =============================================================================
 */

#ifndef USERFS_H
#define USERFS_H

/* Dosya işlemleri VFS üzerinden yapılır (vfs_create, vfs_unlink...) */
void       userfs_init(void);

#endif /* USERFS_H */
