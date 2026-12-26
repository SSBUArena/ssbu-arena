/* runtime/r1_limits.h - sizes os_threads.c and the rollback (r1_state.c, r1_ring.c) share.
 * GT_MAX: guest threads a session can ever make. No place is used again (a state of the ring knows its threads by their places), and a
 * session makes one to three a minute, so the 256 of before were gone after some hours: the threads made after that were not held at a
 * save or load, ran on under it, and their TLS slots did not go back. R1_STK_MAX: guest stacks ever used (all are write-watched). */
#define GT_MAX 4096
#define R1_STK_MAX 4096
