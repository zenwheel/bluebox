/*
 * FPUCond: a 68k program whose control flow is driven by the 68881/68040
 * floating-point conditionals FScc (set a byte on an FPU condition) and
 * FBcc (branch on one).  It exists to be run headless through the 68k JIT
 * (which translates FScc and FBcc natively, PLAN M22) and the interpreter,
 * and to prove the two agree on a real compiled program.
 *
 * It walks a range of doubles x = (i - 100) / 4 for i in 0..255, comparing
 * each with 0.0 by FCMP, then reads the result six ways with FScc (equal,
 * less, greater, not-equal, and through FSEQ/FSNE again) and once with FBcc
 * (FBLT).  The inline assembly fixes the exact opcodes, so no matter what
 * the C compiler would have chosen the block the JIT translates contains
 * FScc (F2xx, ext cc) and FBcc (F29x).  The outcomes are counted and folded
 * into an FNV-1a hash; the counts (one equal, a hundred less, and the FBLT
 * count matching the FSLT count) depend only on the FP comparisons, so a
 * wrong FScc/FBcc translation changes the line.
 *
 * Output: "FPUCond Results" (TEXT/ttxt, one CR-terminated line) beside the
 * application, as the other probes write theirs.  The run ends by returning
 * from main (ExitToShell); the test drives it with machine_run.
 *
 * Uses only the File Manager (no QuickDraw), so it runs under the M0 trap
 * set, like the MemRsrc probe.
 */
#include <Files.h>
#include <string.h>

static char out[256];
static int outLen;

static void put(const char *s)
{
	while (*s && outLen < (int)sizeof out - 1)
		out[outLen++] = *s++;
}

static void putn(long v)
{
	char b[16];
	int i = 15;
	unsigned long u = v < 0 ? (unsigned long)-v : (unsigned long)v;

	b[i] = 0;
	do {
		b[--i] = (char)('0' + u % 10);
		u /= 10;
	} while (u && i > 0);
	if (v < 0 && i > 0)
		b[--i] = '-';
	put(b + i);
}

/* Eight hex digits of v. */
static void puthex(unsigned long v)
{
	static const char d[] = "0123456789ABCDEF";
	int s;

	for (s = 28; s >= 0; s -= 4)
		if (outLen < (int)sizeof out - 1)
			out[outLen++] = d[(v >> s) & 0xF];
}

/*
 * Compare *x with *t by FCMP, then set a byte by FScc for four conditions
 * and take an FBcc (FBLT) branch for a fifth.  Everything is one asm block,
 * so the compiler neither reorders nor substitutes its own float code: the
 * FScc (fseq/fslt/fsgt/fsne) and FBcc (fblt) opcodes are exactly these.
 */
static void fpcond(const double *x, const double *t, unsigned char *eq, unsigned char *lt, unsigned char *gt,
    unsigned char *ne, unsigned char *br)
{
	unsigned char e, l, g, n;
	unsigned long b;

	__asm__ volatile(
	    "fmove.d %5,%%fp0\n\t"  /* fp0 = x */
	    "fmove.d %6,%%fp1\n\t"  /* fp1 = t */
	    "fcmp.x %%fp1,%%fp0\n\t" /* FPSR by fp0 - fp1 */
	    "fseq %0\n\t"           /* FScc: equal */
	    "fslt %1\n\t"           /* FScc: less than */
	    "fsgt %2\n\t"           /* FScc: greater than */
	    "fsne %3\n\t"           /* FScc: not equal */
	    "moveq #0,%4\n\t"
	    "fblt 1f\n\t"           /* FBcc: branch if less than */
	    "bra 2f\n"
	    "1:\tmoveq #1,%4\n"
	    "2:\n\t"
	    : "=&d"(e), "=&d"(l), "=&d"(g), "=&d"(n), "=&d"(b)
	    : "m"(*x), "m"(*t)
	    : "fp0", "fp1");
	*eq = e;
	*lt = l;
	*gt = g;
	*ne = n;
	*br = (unsigned char)b;
}

/* "FPUCond Results" beside the application, as the other probes do. */
static void writeResults(void)
{
	WDPBRec wd;
	FSSpec spec;
	OSErr err;
	short vref, ref;
	long dir, n;

	memset(&wd, 0, sizeof wd);
	PBHGetVolSync(&wd);
	vref = wd.ioWDVRefNum;
	dir = wd.ioWDDirID;

	/* noErr if it is there already, fnfErr if not: either lets us create it. */
	err = FSMakeFSSpec(vref, dir, (ConstStr255Param) "\pFPUCond Results", &spec);
	if (err != noErr && err != fnfErr)
		return;
	FSpDelete(&spec);
	if (FSpCreate(&spec, 'ttxt', 'TEXT', 0) != noErr)
		return;
	if (FSpOpenDF(&spec, fsRdWrPerm, &ref) != noErr)
		return;
	n = outLen;
	FSWrite(ref, &n, out);
	FSClose(ref);
}

int main(void)
{
	unsigned long hash = 2166136261UL; /* FNV-1a offset basis */
	long neq = 0, nlt = 0, ngt = 0, nne = 0, nbr = 0;
	int i;

	for (i = 0; i < 256; i++) {
		double x = (double)(i - 100) * 0.25;
		double t = 0.0;
		unsigned char r[5];
		int k;

		fpcond(&x, &t, &r[0], &r[1], &r[2], &r[3], &r[4]);
		neq += r[0] != 0;
		nlt += r[1] != 0;
		ngt += r[2] != 0;
		nne += r[3] != 0;
		nbr += r[4] != 0;
		for (k = 0; k < 5; k++) {
			hash ^= r[k];
			hash *= 16777619UL;
		}
	}

	put("fpucond eq ");
	putn(neq);
	put(" lt ");
	putn(nlt);
	put(" gt ");
	putn(ngt);
	put(" ne ");
	putn(nne);
	put(" br ");
	putn(nbr);
	put(" hash ");
	puthex(hash & 0xFFFFFFFFUL);
	put("\r");

	writeResults();
	return 0;
}
