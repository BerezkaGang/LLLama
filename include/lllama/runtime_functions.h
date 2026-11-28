#ifndef LLLAMA_RUNTIME_FUNCTIONS_H
#define LLLAMA_RUNTIME_FUNCTIONS_H
#include "runtime_common.h"


// Implemented by the Lama runtime (runtime.a)
aint Lread();
aint Lwrite(aint n);

aint Llength(void *p);
void *Belem(void *p, aint i);
void *Bsta(void *x, aint i, void *v);
void *Barray(aint *args, aint bn);

// Builtins the standard library units call
void *LmakeArray(aint length);
void *LmakeString(aint length);
void *Lclone(aint *args);
void *Li__Infix_4343(aint *args);
void *Lsubstring(aint *args);
aint Lcompare(void *p, void *q);
aint LflatCompare(void *p, void *q);
aint LcompareTags(void *p, void *q);
aint LkindOf(void *p);
aint Lhash(void *p);
void *Lfst(void *v);
void *Lsnd(void *v);
aint LmatchSubString(char *subj, char *patt, aint pos);
aint Lrandom(aint n);
aint Ltime();
void *Lregexp(char *regexp);
aint LregexpMatch(void *b, char *s, aint pos);

void failure(char *s, ...);
void *Bsprintf(char *fmt, ...);

// Strings, s-expressions, closures and patterns
aint LtagHash(char *s);
void *Bsexp(aint *args, aint bn);
void *Bclosure(aint *args, aint bn);
void *Bstring(aint *args);
void *Lstring(aint *args);
aint Btag(void *d, aint t, aint n);
aint Barray_patt(void *d, aint n);
aint Bstring_patt(void *x, void *y);
aint Bboxed_patt(void *x);
aint Bunboxed_patt(void *x);
aint Barray_tag_patt(void *x);
aint Bstring_tag_patt(void *x);
aint Bsexp_tag_patt(void *x);
aint Bclosure_tag_patt(void *x);
void Bmatch_failure(void *v, char *fname, aint line, aint col);
void Bprintf(char *s, ...);

#endif // LLLAMA_RUNTIME_FUNCTIONS_H
