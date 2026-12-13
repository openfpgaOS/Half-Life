/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_LOCAL_SNAPSHOT_H
#define HLP_LOCAL_SNAPSHOT_H
/* Reserved protocol opcodes, emitted only to this process's loopback client. */
#define HLP_SVC_LOCAL_ENTITIES 27
#define HLP_SVC_LOCAL_DELTA 28
int HLP_LocalSnapshotBegin(int allowed,unsigned maximum_records);
void HLP_LocalSnapshotHeader(sizebuf_t *,int command);
void HLP_LocalSnapshotFinish(sizebuf_t *);
void HLP_LocalSnapshotRead(sizebuf_t *);
void HLP_LocalSnapshotEndRead(void);
int HLP_LocalSnapshotNumber(int *);
void HLP_LocalSnapshotReset(void);
int HLP_LocalSnapshotWaitRecord(void);
#endif
