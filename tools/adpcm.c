/* adpcm.c IN.raw OUT.adp LOOP_FRAME : raw 16-bit stereo to IMA ADPCM, one byte per stereo frame (left in the high
 * nibble, right in the low one). Prints the decoder state at LOOP_FRAME ("predL idxL predR idxR"; zeros if
 * LOOP_FRAME < 0). From vr32x-naomi (tools/music/adpcm.c); port/rr_music.c has the matching decoder. */
#include <stdio.h>
#include <stdlib.h>

static const int steps[89] = {
	7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
	107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
	876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871,
	5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623,
	27086, 29794, 32767 };
static const int adj[16] = { -1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8 };

struct st { int pred, idx; };

static int enc(struct st *s, int x)
{
	int step = steps[s->idx], diff = x - s->pred, code = 0, vp = step >> 3;
	if (diff < 0) { code = 8; diff = -diff; }
	if (diff >= step) { code |= 4; diff -= step; vp += step; }
	step >>= 1;
	if (diff >= step) { code |= 2; diff -= step; vp += step; }
	step >>= 1;
	if (diff >= step) { code |= 1; vp += step; }
	s->pred += code & 8 ? -vp : vp;
	if (s->pred > 32767) s->pred = 32767;
	if (s->pred < -32768) s->pred = -32768;
	s->idx += adj[code];
	if (s->idx < 0) s->idx = 0;
	if (s->idx > 88) s->idx = 88;
	return code;
}

int main(int argc, char **argv)
{
	FILE *in, *out;
	struct st l = { 0, 0 }, r = { 0, 0 }, ll = { 0, 0 }, lr = { 0, 0 };
	long loop, f = 0;
	short px[2];
	if (argc < 4) { fprintf(stderr, "uso: adpcm IN.raw OUT.adp LOOP_FRAME\n"); return 1; }
	in = fopen(argv[1], "rb"); out = fopen(argv[2], "wb");
	if (!in || !out) { perror("adpcm"); return 1; }
	loop = atol(argv[3]);
	while (fread(px, 2, 2, in) == 2) {
		if (f == loop) { ll = l; lr = r; }
		fputc(enc(&l, px[0]) << 4 | enc(&r, px[1]), out);
		f++;
	}
	fclose(out);
	printf("%d %d %d %d\n", ll.pred, ll.idx, lr.pred, lr.idx);
	return 0;
}
