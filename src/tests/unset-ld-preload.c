#include <stdio.h>
#include <stdlib.h>

void __attribute__((constructor)) unset_ld_preload ();

void __attribute__((constructor))
unset_ld_preload ()
{
  fprintf (stderr, "Unsetting LD_PRELOAD\n");
  unsetenv ("LD_PRELOAD");
}
