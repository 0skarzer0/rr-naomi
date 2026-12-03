/* Included before every file of the game (-include). */
#ifndef RR_PORT_H
#define RR_PORT_H

/* The PlayStation's scratchpad (1 KB at 0x1F800000), as an array. tools/fixsrc.py turns every literal
   0x1F800xxx of the game into (RR_SPAD + 0xxxx); the symbol D_1F800000 is placed at the same array. */
extern unsigned char rr_spad[1024];
#define RR_SPAD ((unsigned long)rr_spad)

/* ((T *)p)++ : post-increment of p as a pointer to T, whatever type p has. */
#define RR_POSTINC(p, T) ((T *)((p) = (__typeof__(p))((T *)(p) + 1)) - 1)

#endif
